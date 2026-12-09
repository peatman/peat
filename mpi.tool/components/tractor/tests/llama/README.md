# llama.cpp test

`llama_test.c` drives llama.cpp through its C API so that the tractor llama.cpp class (`libtractor.llama.so`, the llama.cpp
shim of `TARGET=class_layers`) has a known sequence of calls to record. `run.sh` builds it twice (plain and with
`-DUSE_MPI`), runs it without and with tractor, and compares the trace with the call counts the program reports.
See the header of `run.sh` for the options and the checks.

The sequence of llama.cpp calls with the defaults (8 tokens, 2 threads) is described below. The numbers depend on the
model: they are for the default `models/7B/ggml-model-q4_0.gguf` (LLaMA-7B, 32 layers, a 32000-token vocabulary, Q4_0
weights, SentencePiece tokenizer). Another model gives other token counts, other graphs and other kernels; the program
reports its own counts, so the checks in `run.sh` do not depend on the model.
**★** marks a function that tractor records: it appears in the trace as its own record. Unmarked calls run in the
program but have no tractor wrapper and never appear in the trace. Counts are per process.

## 1. Setup ([llama_test.c:127-136](llama_test.c#L127-L136))
| Call | What it does |
|---|---|
| `llama_log_set(quiet_log, NULL)` | Sends llama.cpp's log messages to our callback, which prints only errors. |
| `llama_backend_init()` | Global one-time setup of ggml: timing and the CPU feature checks. |
| `llama_model_default_params()` | Default model-load settings. We set `n_gpu_layers = 0` so everything runs on the CPU and all ranks get identical results. |
| ★ `llama_model_load_from_file` (×1) | Reads the GGUF file: the metadata, the vocabulary and the weights (memory-mapped). Some quantized weight types (Q4_0, as in the default model, also Q4_K and IQ4_NL) are "repacked" into a CPU-friendly layout; their matrix multiplications later appear as `ggml_cpu_extra_compute_forward`. |
| `llama_model_get_vocab`, `llama_vocab_n_tokens` | The vocabulary object and its size (32000 for the default model), which we need to scan the logits. |

## 2. Tokenizing the prompt ([:139-144](llama_test.c#L139-L144))
★ `llama_tokenize` (×2) turns text into token ids, in two calls:
1. With no buffer it returns −(number of tokens): here −5, for `<s>` plus "Once", "upon", "a" and "time".
2. With a buffer of that size it fills in the ids.

`add_special=true` adds the BOS token `<s>`. `parse_special=true` recognizes special-token text in the prompt.

## 3. First context, sampler, batch ([:146-157](llama_test.c#L146-L157))
| Call | What it does |
|---|---|
| `llama_context_default_params()` | The context settings, which we then change: `n_ctx = n_prompt + n_predict` (KV cache size), `n_batch = n_prompt` (largest batch per call), `n_threads` / `n_threads_batch`. `n_ubatch` keeps its default of 512, so the whole prompt is one micro-batch. |
| ★ `llama_init_from_model` (#1) | Creates the inference state on top of the read-only model: KV cache, output buffers, the ggml backend scheduler and the CPU thread pool. The scheduler reserves its graph memory: ★ `ggml_backend_sched_reserve` records under it. |
| `llama_sampler_chain_init` + `llama_sampler_chain_add(llama_sampler_init_greedy())` | A sampler chain with a single greedy step, which always takes the most probable token. The output is deterministic. |
| `llama_batch_ext_init(ctx)` | The input container for `llama_process`: tokens, positions, sequence ids, and which tokens produce logits. |

`batch_set()` ([:57-66](llama_test.c#L57-L66)) fills the batch:
- `llama_batch_ext_clear` empties it.
- `llama_batch_ext_add_token(batch, seq 0, token)` adds a token.
- `llama_batch_ext_set_pos` sets the token's position.
- `llama_batch_ext_set_output_logits(batch, n-1, true)` asks for logits of the last token only.

The prompt is printed back with ★ `llama_token_to_piece` (×5): token id → text piece, "▁Once" → " Once".

## 4. Generation loop ([:163-177](llama_test.c#L163-L177))
```
batch = prompt (5 tokens, pos 0..4)  → llama_process   (1 micro-batch → 1 graph run)
loop: sample → print piece → batch = new token (pos 5, 6, …) → llama_process   (1 graph run each)
```
- ★ **`llama_process(ctx, LLAMA_PROCESS_TYPE_DECODE, batch)`** runs the forward pass.
  - The first call processes all 5 prompt tokens at once (prefill). Later calls process one new token each, using the KV cache.
  - Inside, for each micro-batch:
    1. llama.cpp builds the ggml graph for the model's architecture (for the default model: embeddings, 32 transformer layers, the output layer).
    2. ★ `ggml_backend_sched_alloc_graph` assigns its memory, only when the graph's shape changes.
    3. ★ `ggml_backend_sched_graph_compute_async` runs it.
    4. ★ `ggml_backend_sched_synchronize` waits for it to finish.
    5. The inputs (token ids, positions, KV cache indices, masks) are copied into the graph with ★ `ggml_backend_tensor_set`,
       the logits out of it with ★ `ggml_backend_tensor_get_async`; the CPU backend has no asynchronous copies, so each
       of those has a ★ `ggml_backend_tensor_get` record under it.
  - With the ggml shim (`libtractor.ggml.so`) preloaded as well, the CPU backend underneath is recorded too: ★ `ggml_graph_compute` for each
    graph, and on every thread ★ `ggml_cpu_extra_compute_forward` (repacked matrix multiplications) or
    ★ `ggml_compute_forward_<op>` (`rms_norm_mul_fused`, `rope`, `set_rows`, …).
- ★ **`llama_sampler_sample(smpl, ctx, -1)`** runs the sampler chain on the last output's logits and returns a token.
  It calls ★ `llama_get_logits_ith` internally, which is why the trace has twice as many of those records as the
  program's own calls. The chain runs its samplers with ★ `llama_sampler_apply` and ★ `llama_sampler_accept`: one record for
  the chain and one for each sampler in it (here only greedy), so two of each per sample.
- ★ **`llama_get_logits_ith(ctx, -1)`** returns the raw scores, one per vocabulary token. The test finds the highest
  score itself and checks that the greedy sampler picked the same token.
- `llama_vocab_is_eog(id)` checks for end of generation (`</s>`).
- ★ `llama_token_to_piece` adds the new token's text (×8).

The loop stops after the 8th token without decoding it, so this phase makes 8 `llama_process` calls and 8 graph runs.

## 5. KV cache, state and detokenization ([:179-209](llama_test.c#L179-L209))
The KV cache of sequence 0 after the generation (positions 0..11: the last token is not decoded) goes through a save / remove / restore / clear cycle,
checked with `llama_memory_seq_pos_max` (not recorded) after every step:
| Call | What it does |
|---|---|
| ★ `llama_synchronize` | Waits for the last computation, so that the cache holds its keys and values. |
| ★ `llama_state_seq_get_size` | The size of the sequence's state. It has a ★ `llama_state_seq_get_size_ext` record under it: the plain function calls the `_ext` one through the PLT. |
| ★ `llama_state_seq_get_data` | Copies the sequence's KV cache into a buffer (with an `_ext` record under it). |
| ★ `llama_memory_seq_rm(mem, 0, -1, -1)` | Removes the whole sequence: `pos_max` becomes −1. |
| ★ `llama_state_seq_set_data` | Restores the sequence from the buffer (with an `_ext` record under it): `pos_max` is the same as before. |
| ★ `llama_memory_clear(mem, true)` | Empties the cache, data buffers included. |
| ★ `llama_detokenize` | The prompt tokens back into text, BOS removed: the result must contain the prompt. |

## 6. Free the first context ([:211-213](llama_test.c#L211-L213))
`llama_batch_ext_free(batch)`, then ★ `llama_free(ctx)` (#1) frees the KV cache, the scheduler and the thread pool.
The model stays loaded.

## 7. Chunked prefill in a second context ([:215-229](llama_test.c#L215-L229))
```
new context with n_ubatch = 2
batch = prompt (5 tokens, pos 0..4) → llama_process → micro-batches [0,1] [2,3] [4] → 3 graph runs
```
| Call | What it does |
|---|---|
| `cparams.n_ubatch = 2` | The micro-batch size. llama.cpp fixes it when the context is created and has no setter, hence the new context. |
| ★ `llama_init_from_model` (#2) | A fresh context with an empty KV cache and micro-batches of 2 tokens. |
| `llama_n_ubatch(ctx)` | Checks that the context really uses 2. llama.cpp would reduce it if it were larger than `n_batch`. |
| `llama_batch_ext_init`, `llama_sampler_reset`, `batch_set` | A new batch for the new context, holding the same 5 prompt tokens at positions 0..4. The sampler reset does nothing for greedy but is the correct thing to do between sequences. |
| ★ `llama_process` (#9) | **One call that runs 3 graphs** (2+2+1 tokens). Each micro-batch writes its keys and values into the KV cache before the next one reads them. Only the last micro-batch produces logits. In the trace, 3 `ggml_backend_sched_graph_compute_async` records sit under this single `llama_process`. |
| ★ `llama_sampler_sample` + ★ `llama_get_logits_ith` | The first token after the prompt. It must equal the first token of phase 4, which shows that the chunked prefill computed the same result. |
| `llama_batch_ext_free`, ★ `llama_free` (#2) | Frees the second context. |

## 8. Cleanup ([:231-234](llama_test.c#L231-L234))
`llama_sampler_free`, ★ `llama_model_free` (the weights), `llama_backend_free` (global ggml teardown).

## Counts per process for 8 tokens
| Function | Count | Why |
|---|---|---|
| `llama_init_from_model` / `llama_free` | 2 / 2 | first context + chunked-prefill context |
| `llama_tokenize` | 2 | size query + real call |
| `llama_process` | 9 | prompt + 7 single tokens + chunked prompt |
| `ggml_backend_sched_graph_compute_async` | 11 | 1 + 7 + **3** (chunked) |
| `ggml_backend_sched_alloc_graph` | 4 | whenever the graph shape changes (here 4 times) |
| `llama_sampler_sample` | 9 | 8 generated + 1 after the chunked prefill |
| `llama_get_logits_ith` | 9 (trace: 18) | the test's own calls + 9 from inside the sampler |
| `llama_token_to_piece` | 13 | 5 prompt + 8 generated |
| `llama_sampler_apply` / `llama_sampler_accept` | 18 / 18 (trace only) | chain + greedy, per `llama_sampler_sample` |
| `llama_synchronize`, `llama_state_seq_get_size`, `llama_state_seq_get_data`, `llama_state_seq_set_data`, `llama_memory_seq_rm`, `llama_memory_clear`, `llama_detokenize` | 1 each | phase 5 (the three `_ext` functions: 1 each in the trace) |
| `ggml_backend_sched_reserve` | 6 (trace only) | at the creation of the two contexts |
| `ggml_backend_tensor_set` / `_get_async` / `_get` | 220 / 9 / 53 (trace only, rank 0 of the default run) | graph inputs and logits, and the copies made while the model loads and the contexts are created; not checked: they depend on llama.cpp |

`run.sh` checks every count on the `calls` line exactly, except `llama_get_logits_ith`, which must be at least the
program's count. It also requires more graph runs than `llama_process` calls, which shows the chunking happened.
The `ggml_backend_sched_alloc_graph` count isn't checked: it depends on llama.cpp's graph reuse.

## Arguments
The llama.cpp records carry argument values (the fields 4 and 5 of their `mpi_func.inc` entries), written in hex after the
function name as `<in>:<out>:0:<in values>:<out values>`. Examples from rank 0:
```
llama_process:3:1:0:1:5:1:0                                     type DECODE, 5 tokens, 1 output; returned 0
llama_memory_seq_rm:3:1:0:0:ffffffffffffffff:ffffffffffffffff:1  seq 0, p0 -1, p1 -1; returned true
ggml_backend_sched_graph_compute_async:1:1:0:2b3:0               a graph of 691 nodes; GGML_STATUS_SUCCESS
ggml_backend_tensor_get_async:2:0:0:0:1f400                      offset 0, 128000 bytes (the logits)
llama_sampler_apply:1:2:0:7d00:7d00:74c4                         32000 candidates in, 32000 out, selected index
```
The program also prints `batches <rank>: tokens=<n> outputs=<n>`, the sums over its `llama_process` batches (17 tokens:
5 + 7 + 5, and 9 outputs for 8 tokens). `run.sh` checks that the `llama_process` records of each rank have these sums
(the shim counts the tokens in `llama_batch_ext_add_token` & co.), that all of them are decoder passes that returned 0,
that there is no `llama_process_encode` record (a shim built with `_T_LLAMA_PROCESS_ENCODE_ID_` would have one per encoder pass), and the arguments of the `llama_memory_seq_rm` record.
