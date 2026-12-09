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

// Build probe of the llama.cpp layer (LLAMA_PARSE, not part of the library): compiled by the Makefile and CMakeLists.txt
// against the llama.cpp headers found. Every public function tractor wraps (the CLASS_LLAMA entries of mpi_func.inc and
// ggml_graph_compute of CLASS_GGML_CPU) is taken with the exact signature of its wrapper: a llama.cpp with another API
// (older, without llama_process, or changed parameters - two are structures passed by value) fails here, and is then
// left out (LLAMA_PARSE=auto) or stops the build (LLAMA_PARSE=on), instead of breaking the wrappers.
// Keep in sync with the CLASS_LLAMA entries of mpi_func.inc.

#include "llama.h"

typedef struct llama_model *(*t_model_load_from_file)(const char *, struct llama_model_params);
typedef struct llama_context *(*t_init_from_model)(struct llama_model *, struct llama_context_params);
typedef int32_t (*t_tokenize)(const struct llama_vocab *, const char *, int32_t, llama_token *, int32_t, bool, bool);
typedef int32_t (*t_process)(struct llama_context *, enum llama_process_type, struct llama_batch_ext *);
typedef float *(*t_get_logits_ith)(struct llama_context *, int32_t);
typedef llama_token (*t_sampler_sample)(struct llama_sampler *, struct llama_context *, int32_t);
typedef int32_t (*t_token_to_piece)(const struct llama_vocab *, llama_token, char *, int32_t, int32_t, bool);
typedef void (*t_free)(struct llama_context *);
typedef void (*t_model_free)(struct llama_model *);
typedef bool (*t_sched_alloc_graph)(ggml_backend_sched_t, struct ggml_cgraph *);
typedef enum ggml_status (*t_sched_graph_compute_async)(ggml_backend_sched_t, struct ggml_cgraph *);
typedef void (*t_sched_synchronize)(ggml_backend_sched_t);
typedef enum ggml_status (*t_graph_compute)(struct ggml_cgraph *, struct ggml_cplan *);

static t_model_load_from_file p_model_load_from_file = llama_model_load_from_file;
static t_init_from_model p_init_from_model = llama_init_from_model;
static t_tokenize p_tokenize = llama_tokenize;
static t_process p_process = llama_process;
static t_get_logits_ith p_get_logits_ith = llama_get_logits_ith;
static t_sampler_sample p_sampler_sample = llama_sampler_sample;
static t_token_to_piece p_token_to_piece = llama_token_to_piece;
static t_free p_free = llama_free;
static t_model_free p_model_free = llama_model_free;
static t_sched_alloc_graph p_sched_alloc_graph = ggml_backend_sched_alloc_graph;
static t_sched_graph_compute_async p_sched_graph_compute_async = ggml_backend_sched_graph_compute_async;
static t_sched_synchronize p_sched_synchronize = ggml_backend_sched_synchronize;
static t_graph_compute p_graph_compute = ggml_graph_compute;

// memory, state, outputs, sampling, loading/adapters, text, training, ggml-backend copies
typedef void (*t_llama_memory_clear)(llama_memory_t, bool);
static t_llama_memory_clear p_llama_memory_clear = llama_memory_clear;
typedef bool (*t_llama_memory_seq_rm)(llama_memory_t, llama_seq_id, llama_pos, llama_pos);
static t_llama_memory_seq_rm p_llama_memory_seq_rm = llama_memory_seq_rm;
typedef void (*t_llama_memory_seq_cp)(llama_memory_t, llama_seq_id, llama_seq_id, llama_pos, llama_pos);
static t_llama_memory_seq_cp p_llama_memory_seq_cp = llama_memory_seq_cp;
typedef void (*t_llama_memory_seq_keep)(llama_memory_t, llama_seq_id);
static t_llama_memory_seq_keep p_llama_memory_seq_keep = llama_memory_seq_keep;
typedef void (*t_llama_memory_seq_add)(llama_memory_t, llama_seq_id, llama_pos, llama_pos, llama_pos);
static t_llama_memory_seq_add p_llama_memory_seq_add = llama_memory_seq_add;
typedef void (*t_llama_memory_seq_div)(llama_memory_t, llama_seq_id, llama_pos, llama_pos, int);
static t_llama_memory_seq_div p_llama_memory_seq_div = llama_memory_seq_div;
typedef size_t (*t_llama_state_get_size)(struct llama_context*);
static t_llama_state_get_size p_llama_state_get_size = llama_state_get_size;
typedef size_t (*t_llama_state_get_data)(struct llama_context*, uint8_t*, size_t);
static t_llama_state_get_data p_llama_state_get_data = llama_state_get_data;
typedef size_t (*t_llama_state_set_data)(struct llama_context*, const uint8_t*, size_t);
static t_llama_state_set_data p_llama_state_set_data = llama_state_set_data;
typedef bool (*t_llama_state_load_file)(struct llama_context*, const char*, llama_token*, size_t, size_t*);
static t_llama_state_load_file p_llama_state_load_file = llama_state_load_file;
typedef bool (*t_llama_state_save_file)(struct llama_context*, const char*, const llama_token*, size_t);
static t_llama_state_save_file p_llama_state_save_file = llama_state_save_file;
typedef size_t (*t_llama_state_seq_get_size)(struct llama_context*, llama_seq_id);
static t_llama_state_seq_get_size p_llama_state_seq_get_size = llama_state_seq_get_size;
typedef size_t (*t_llama_state_seq_get_data)(struct llama_context*, uint8_t*, size_t, llama_seq_id);
static t_llama_state_seq_get_data p_llama_state_seq_get_data = llama_state_seq_get_data;
typedef size_t (*t_llama_state_seq_set_data)(struct llama_context*, const uint8_t*, size_t, llama_seq_id);
static t_llama_state_seq_set_data p_llama_state_seq_set_data = llama_state_seq_set_data;
typedef size_t (*t_llama_state_seq_save_file)(struct llama_context*, const char*, llama_seq_id, const llama_token*, size_t);
static t_llama_state_seq_save_file p_llama_state_seq_save_file = llama_state_seq_save_file;
typedef size_t (*t_llama_state_seq_load_file)(struct llama_context*, const char*, llama_seq_id, llama_token*, size_t, size_t*);
static t_llama_state_seq_load_file p_llama_state_seq_load_file = llama_state_seq_load_file;
typedef size_t (*t_llama_state_seq_get_size_ext)(struct llama_context*, llama_seq_id, llama_state_seq_flags);
static t_llama_state_seq_get_size_ext p_llama_state_seq_get_size_ext = llama_state_seq_get_size_ext;
typedef size_t (*t_llama_state_seq_get_data_ext)(struct llama_context*, uint8_t*, size_t, llama_seq_id, llama_state_seq_flags);
static t_llama_state_seq_get_data_ext p_llama_state_seq_get_data_ext = llama_state_seq_get_data_ext;
typedef size_t (*t_llama_state_seq_set_data_ext)(struct llama_context*, const uint8_t*, size_t, llama_seq_id, llama_state_seq_flags);
static t_llama_state_seq_set_data_ext p_llama_state_seq_set_data_ext = llama_state_seq_set_data_ext;
typedef void (*t_llama_synchronize)(struct llama_context*);
static t_llama_synchronize p_llama_synchronize = llama_synchronize;
typedef float* (*t_llama_get_logits)(struct llama_context*);
static t_llama_get_logits p_llama_get_logits = llama_get_logits;
typedef float* (*t_llama_get_embeddings)(struct llama_context*);
static t_llama_get_embeddings p_llama_get_embeddings = llama_get_embeddings;
typedef float* (*t_llama_get_embeddings_ith)(struct llama_context*, int32_t);
static t_llama_get_embeddings_ith p_llama_get_embeddings_ith = llama_get_embeddings_ith;
typedef float* (*t_llama_get_embeddings_seq)(struct llama_context*, llama_seq_id);
static t_llama_get_embeddings_seq p_llama_get_embeddings_seq = llama_get_embeddings_seq;
typedef void (*t_llama_sampler_apply)(struct llama_sampler*, llama_token_data_array*);
static t_llama_sampler_apply p_llama_sampler_apply = llama_sampler_apply;
typedef void (*t_llama_sampler_accept)(struct llama_sampler*, llama_token);
static t_llama_sampler_accept p_llama_sampler_accept = llama_sampler_accept;
typedef struct llama_sampler* (*t_llama_sampler_init_grammar)(const struct llama_vocab*, const char*, const char*);
static t_llama_sampler_init_grammar p_llama_sampler_init_grammar = llama_sampler_init_grammar;
typedef struct llama_sampler* (*t_llama_sampler_init_grammar_lazy_patterns)(const struct llama_vocab*, const char*, const char*, const char**, size_t, const llama_token*, size_t);
static t_llama_sampler_init_grammar_lazy_patterns p_llama_sampler_init_grammar_lazy_patterns = llama_sampler_init_grammar_lazy_patterns;
typedef struct llama_sampler* (*t_llama_sampler_init_dry)(const struct llama_vocab*, float, float, int32_t, int32_t, const char**, size_t);
static t_llama_sampler_init_dry p_llama_sampler_init_dry = llama_sampler_init_dry;
typedef struct llama_model* (*t_llama_model_load_from_splits)(const char**, size_t, struct llama_model_params);
static t_llama_model_load_from_splits p_llama_model_load_from_splits = llama_model_load_from_splits;
typedef struct llama_model* (*t_llama_model_load_from_file_ptr)(FILE*, struct llama_model_params);
static t_llama_model_load_from_file_ptr p_llama_model_load_from_file_ptr = llama_model_load_from_file_ptr;
typedef void (*t_llama_model_save_to_file)(const struct llama_model*, const char*);
static t_llama_model_save_to_file p_llama_model_save_to_file = llama_model_save_to_file;
typedef uint32_t (*t_llama_model_quantize)(const char*, const char*, const llama_model_quantize_params*);
static t_llama_model_quantize p_llama_model_quantize = llama_model_quantize;
typedef struct llama_adapter_lora* (*t_llama_adapter_lora_init)(struct llama_model*, const char*);
static t_llama_adapter_lora_init p_llama_adapter_lora_init = llama_adapter_lora_init;
typedef int32_t (*t_llama_set_adapters_lora)(struct llama_context*, struct llama_adapter_lora**, size_t, float*);
static t_llama_set_adapters_lora p_llama_set_adapters_lora = llama_set_adapters_lora;
typedef int32_t (*t_llama_set_adapter_cvec)(struct llama_context*, const float*, size_t, int32_t, int32_t, int32_t);
static t_llama_set_adapter_cvec p_llama_set_adapter_cvec = llama_set_adapter_cvec;
typedef int32_t (*t_llama_detokenize)(const struct llama_vocab*, const llama_token*, int32_t, char*, int32_t, bool, bool);
static t_llama_detokenize p_llama_detokenize = llama_detokenize;
typedef int32_t (*t_llama_chat_apply_template)(const char*, const struct llama_chat_message*, size_t, bool, char*, int32_t);
static t_llama_chat_apply_template p_llama_chat_apply_template = llama_chat_apply_template;
typedef void (*t_llama_opt_init)(struct llama_context*, struct llama_model*, struct llama_opt_params);
static t_llama_opt_init p_llama_opt_init = llama_opt_init;
typedef void (*t_llama_opt_epoch)(struct llama_context*, ggml_opt_dataset_t, ggml_opt_result_t, ggml_opt_result_t, int64_t, ggml_opt_epoch_callback, ggml_opt_epoch_callback);
static t_llama_opt_epoch p_llama_opt_epoch = llama_opt_epoch;
typedef bool (*t_ggml_backend_sched_reserve)(ggml_backend_sched_t, struct ggml_cgraph*);
static t_ggml_backend_sched_reserve p_ggml_backend_sched_reserve = ggml_backend_sched_reserve;
typedef enum ggml_status (*t_ggml_backend_sched_graph_compute)(ggml_backend_sched_t, struct ggml_cgraph*);
static t_ggml_backend_sched_graph_compute p_ggml_backend_sched_graph_compute = ggml_backend_sched_graph_compute;
typedef void (*t_ggml_backend_tensor_set)(struct ggml_tensor*, const void*, size_t, size_t);
static t_ggml_backend_tensor_set p_ggml_backend_tensor_set = ggml_backend_tensor_set;
typedef void (*t_ggml_backend_tensor_get)(const struct ggml_tensor*, void*, size_t, size_t);
static t_ggml_backend_tensor_get p_ggml_backend_tensor_get = ggml_backend_tensor_get;
typedef void (*t_ggml_backend_tensor_set_async)(ggml_backend_t, struct ggml_tensor*, const void*, size_t, size_t);
static t_ggml_backend_tensor_set_async p_ggml_backend_tensor_set_async = ggml_backend_tensor_set_async;
typedef void (*t_ggml_backend_tensor_get_async)(ggml_backend_t, const struct ggml_tensor*, void*, size_t, size_t);
static t_ggml_backend_tensor_get_async p_ggml_backend_tensor_get_async = ggml_backend_tensor_get_async;
static void (*const p_added[])(void) = {
    (void (*)(void))p_llama_memory_clear,
    (void (*)(void))p_llama_memory_seq_rm,
    (void (*)(void))p_llama_memory_seq_cp,
    (void (*)(void))p_llama_memory_seq_keep,
    (void (*)(void))p_llama_memory_seq_add,
    (void (*)(void))p_llama_memory_seq_div,
    (void (*)(void))p_llama_state_get_size,
    (void (*)(void))p_llama_state_get_data,
    (void (*)(void))p_llama_state_set_data,
    (void (*)(void))p_llama_state_load_file,
    (void (*)(void))p_llama_state_save_file,
    (void (*)(void))p_llama_state_seq_get_size,
    (void (*)(void))p_llama_state_seq_get_data,
    (void (*)(void))p_llama_state_seq_set_data,
    (void (*)(void))p_llama_state_seq_save_file,
    (void (*)(void))p_llama_state_seq_load_file,
    (void (*)(void))p_llama_state_seq_get_size_ext,
    (void (*)(void))p_llama_state_seq_get_data_ext,
    (void (*)(void))p_llama_state_seq_set_data_ext,
    (void (*)(void))p_llama_synchronize,
    (void (*)(void))p_llama_get_logits,
    (void (*)(void))p_llama_get_embeddings,
    (void (*)(void))p_llama_get_embeddings_ith,
    (void (*)(void))p_llama_get_embeddings_seq,
    (void (*)(void))p_llama_sampler_apply,
    (void (*)(void))p_llama_sampler_accept,
    (void (*)(void))p_llama_sampler_init_grammar,
    (void (*)(void))p_llama_sampler_init_grammar_lazy_patterns,
    (void (*)(void))p_llama_sampler_init_dry,
    (void (*)(void))p_llama_model_load_from_splits,
    (void (*)(void))p_llama_model_load_from_file_ptr,
    (void (*)(void))p_llama_model_save_to_file,
    (void (*)(void))p_llama_model_quantize,
    (void (*)(void))p_llama_adapter_lora_init,
    (void (*)(void))p_llama_set_adapters_lora,
    (void (*)(void))p_llama_set_adapter_cvec,
    (void (*)(void))p_llama_detokenize,
    (void (*)(void))p_llama_chat_apply_template,
    (void (*)(void))p_llama_opt_init,
    (void (*)(void))p_llama_opt_epoch,
    (void (*)(void))p_ggml_backend_sched_reserve,
    (void (*)(void))p_ggml_backend_sched_graph_compute,
    (void (*)(void))p_ggml_backend_tensor_set,
    (void (*)(void))p_ggml_backend_tensor_get,
    (void (*)(void))p_ggml_backend_tensor_set_async,
    (void (*)(void))p_ggml_backend_tensor_get_async,
};

#ifdef _PARSE_LLAMA_DEPRECATED_
typedef int32_t (*t_decode)(struct llama_context *, struct llama_batch);
static t_decode p_decode = llama_decode;
static t_decode p_encode = llama_encode;
#endif

int main()
{
    // referenced, so that -Wunused does not matter; never run (the probe is only compiled)
    return p_model_load_from_file == 0 || p_init_from_model == 0 || p_tokenize == 0 || p_process == 0 || p_get_logits_ith == 0 ||
           p_sampler_sample == 0 || p_token_to_piece == 0 || p_free == 0 || p_model_free == 0 || p_sched_alloc_graph == 0 ||
           p_sched_graph_compute_async == 0 || p_sched_synchronize == 0 || p_graph_compute == 0 || p_added[0] == 0
#ifdef _PARSE_LLAMA_DEPRECATED_
           || p_decode == 0 || p_encode == 0
#endif
        ;
}
