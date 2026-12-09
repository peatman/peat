/*
 * This file is part of PEAT (Performance Estimation & Analysing Toolkit).
 * Copyright (C) 2026 by Alex Knyazev
 *
 * PEAT is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * PEAT is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with PEAT.  If not, see <https://www.gnu.org/licenses/>.
 */

/* Helpers of the llama.cpp shim (included by the generated mpi_layer_llama.cpp only, mpi_layer.pl llama_section) for the
 * argument values of the CLASS_LLAMA records (fields 4 and 5 of their mpi_func.inc entries).
 *
 * llama_batch_ext is opaque and llama.h has no way to ask it for its number of tokens, so the shim counts them itself: the
 * calls that fill a batch (llama_batch_ext_add, _add_token, _add_embd, _add_embd_row, _set_output_logits, _set_output_embd)
 * and those that empty or free it are wrapped here. They make no records (one per token would cost more than the call),
 * they only keep, per batch, the number of tokens (index of the last added + 1) and of outputs (set to true minus set to
 * false since the last clear: exact unless a token's output flag is set twice to the same value). llama_process records
 * them; a batch that was filled before the shim saw it, or one of more than T_LLAMA_BATCHES batches alive at the same time,
 * gives -1. A thread mostly fills one batch, so it keeps the slot of its last batch and finds it without a search.
 *
 * Functions of llama.cpp / ggml that are not wrapped are called through dlsym(RTLD_DEFAULT) pointers, so the shim has no
 * undefined llama.cpp / ggml symbols: preloaded into a program without llama.cpp it still loads (also with BIND_NOW). */
#ifndef __T_LLAMA_BATCH_H__
#define __T_LLAMA_BATCH_H__

extern "C++" { /* included inside the extern "C" block of the generated wrappers, whose linkage the wrappers here need */
#include <atomic>
}
#include <dlfcn.h>
#include "llama.h"

#define T_LLAMA_BATCHES 64

struct t_llama_batch_count {
    std::atomic<const void *> batch;
    std::atomic<int> n_tokens;
    std::atomic<int> n_outputs;
};
static t_llama_batch_count t_llama_batches[T_LLAMA_BATCHES];
static thread_local int t_llama_batch_last = -1; /* slot of the last batch of this thread */

/* the slot of batch, a new one if create and it has none (NULL: none, or all taken) */
static t_llama_batch_count *t_llama_batch_slot(const void *batch, bool create)
{
    if (!batch)
        return NULL;
    const int last = t_llama_batch_last;
    if (last >= 0 && t_llama_batches[last].batch.load(std::memory_order_relaxed) == batch)
        return &t_llama_batches[last];
    for (int i = 0; i < T_LLAMA_BATCHES; i++) {
        if (t_llama_batches[i].batch.load(std::memory_order_relaxed) == batch) {
            t_llama_batch_last = i;
            return &t_llama_batches[i];
        }
    }
    if (!create)
        return NULL;
    for (int i = 0; i < T_LLAMA_BATCHES; i++) {
        const void *expected = NULL;
        if (t_llama_batches[i].batch.load(std::memory_order_relaxed) == NULL &&
            t_llama_batches[i].batch.compare_exchange_strong(expected, batch)) { /* taken: only now its counts are ours */
            t_llama_batches[i].n_tokens.store(0, std::memory_order_relaxed);
            t_llama_batches[i].n_outputs.store(0, std::memory_order_relaxed);
            t_llama_batch_last = i;
            return &t_llama_batches[i];
        }
    }
    return NULL;
}

/* the values llama_process records */
static inline long long t_llama_batch_tokens(const void *batch)
{
    t_llama_batch_count *s = t_llama_batch_slot(batch, false);
    return s ? s->n_tokens.load(std::memory_order_relaxed) : -1;
}
static inline long long t_llama_batch_outputs(const void *batch)
{
    t_llama_batch_count *s = t_llama_batch_slot(batch, false);
    if (!s)
        return -1;
    const int n = s->n_outputs.load(std::memory_order_relaxed);
    return n > 0 ? n : 0;
}

static void t_llama_batch_added(const void *batch, int32_t idx)
{
    if (idx < 0)
        return;
    t_llama_batch_count *s = t_llama_batch_slot(batch, true);
    if (s)
        s->n_tokens.store(idx + 1, std::memory_order_relaxed);
}
static void t_llama_batch_output(const void *batch, bool ok, bool value)
{
    if (!ok)
        return;
    t_llama_batch_count *s = t_llama_batch_slot(batch, true);
    if (s)
        s->n_outputs.fetch_add(value ? 1 : -1, std::memory_order_relaxed);
}

#define T_LLAMA_REAL(ret, name, args)                                                                                       \
    static ret(*t_real_##name) args = 0;                                                                                    \
    if (!t_real_##name)                                                                                                     \
        t_real_##name = reinterpret_cast<ret(*) args>(dlsym(RTLD_NEXT, #name))

/* the wrappers: pass through and count */
void llama_batch_ext_clear(struct llama_batch_ext *batch)
{
    T_LLAMA_REAL(void, llama_batch_ext_clear, (struct llama_batch_ext *));
    t_real_llama_batch_ext_clear(batch);
    t_llama_batch_count *s = t_llama_batch_slot(batch, true);
    if (s) {
        s->n_tokens.store(0, std::memory_order_relaxed);
        s->n_outputs.store(0, std::memory_order_relaxed);
    }
}
void llama_batch_ext_free(struct llama_batch_ext *batch)
{
    T_LLAMA_REAL(void, llama_batch_ext_free, (struct llama_batch_ext *));
    t_llama_batch_count *s = t_llama_batch_slot(batch, false);
    if (s)
        s->batch.store(NULL); /* the address may come back with the next batch */
    t_real_llama_batch_ext_free(batch);
}
int32_t llama_batch_ext_add(struct llama_batch_ext *batch, llama_seq_id seq_id)
{
    T_LLAMA_REAL(int32_t, llama_batch_ext_add, (struct llama_batch_ext *, llama_seq_id));
    const int32_t idx = t_real_llama_batch_ext_add(batch, seq_id);
    t_llama_batch_added(batch, idx);
    return idx;
}
int32_t llama_batch_ext_add_token(struct llama_batch_ext *batch, llama_seq_id seq_id, llama_token id)
{
    T_LLAMA_REAL(int32_t, llama_batch_ext_add_token, (struct llama_batch_ext *, llama_seq_id, llama_token));
    const int32_t idx = t_real_llama_batch_ext_add_token(batch, seq_id, id);
    t_llama_batch_added(batch, idx);
    return idx;
}
int32_t llama_batch_ext_add_embd(struct llama_batch_ext *batch, llama_seq_id seq_id, struct llama_embd embd)
{
    T_LLAMA_REAL(int32_t, llama_batch_ext_add_embd, (struct llama_batch_ext *, llama_seq_id, struct llama_embd));
    const int32_t idx = t_real_llama_batch_ext_add_embd(batch, seq_id, embd);
    t_llama_batch_added(batch, idx);
    return idx;
}
int32_t llama_batch_ext_add_embd_row(struct llama_batch_ext *batch, llama_seq_id seq_id, int32_t row)
{
    T_LLAMA_REAL(int32_t, llama_batch_ext_add_embd_row, (struct llama_batch_ext *, llama_seq_id, int32_t));
    const int32_t idx = t_real_llama_batch_ext_add_embd_row(batch, seq_id, row);
    t_llama_batch_added(batch, idx);
    return idx;
}
bool llama_batch_ext_set_output_logits(struct llama_batch_ext *batch, int32_t idx, bool value)
{
    T_LLAMA_REAL(bool, llama_batch_ext_set_output_logits, (struct llama_batch_ext *, int32_t, bool));
    const bool ok = t_real_llama_batch_ext_set_output_logits(batch, idx, value);
    t_llama_batch_output(batch, ok, value);
    return ok;
}
bool llama_batch_ext_set_output_embd(struct llama_batch_ext *batch, int32_t idx, bool value)
{
    T_LLAMA_REAL(bool, llama_batch_ext_set_output_embd, (struct llama_batch_ext *, int32_t, bool));
    const bool ok = t_real_llama_batch_ext_set_output_embd(batch, idx, value);
    t_llama_batch_output(batch, ok, value);
    return ok;
}

/* the id of a llama_process record: the type (encoder or decoder pass) is its first argument. Defined, the switch
   _T_LLAMA_PROCESS_ENCODE_ID_ records the encoder pass under an id of its own, llama_process_encode, which the
   function statistics and the run-time function switches then tell apart (off: one id for both). */
#ifdef _T_LLAMA_PROCESS_ENCODE_ID_
#define T_LLAMA_PROCESS_ID(type) ((type) == LLAMA_PROCESS_TYPE_ENCODE ? LLAMA_PROCESS_ENCODE_ID_THROUGH : LLAMA_PROCESS_ID_THROUGH)
#else
#define T_LLAMA_PROCESS_ID(type) LLAMA_PROCESS_ID_THROUGH
#endif

/* the number of nodes of a ggml graph (ggml_graph_n_nodes, not wrapped), -1 if unknown */
static inline long long t_ggml_graph_nodes(struct ggml_cgraph *graph)
{
    static int (*n_nodes)(struct ggml_cgraph *) = 0;
    if (!n_nodes)
        n_nodes = reinterpret_cast<int (*)(struct ggml_cgraph *)>(dlsym(RTLD_DEFAULT, "ggml_graph_n_nodes"));
    return graph && n_nodes ? n_nodes(graph) : -1;
}

#endif /* __T_LLAMA_BATCH_H__ */
