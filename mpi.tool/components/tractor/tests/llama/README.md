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

## 1. Setup ([llama_test.c:121-130](llama_test.c#L121-L130))
| Call | What it does |
|---|---|
| `llama_log_set(quiet_log, NULL)` | Sends llama.cpp's log messages to our callback, which prints only errors. |
| `llama_backend_init()` | Global one-time setup of ggml: timing and the CPU feature checks. |
| `llama_model_default_params()` | Default model-load settings. We set `n_gpu_layers = 0` so everything runs on the CPU and all ranks get identical results. |
| ★ `llama_model_load_from_file` (×1) | Reads the GGUF file: the metadata, the vocabulary and the weights (memory-mapped). Some quantized weight types (Q4_0, as in the default model, also Q4_K and IQ4_NL) are "repacked" into a CPU-friendly layout; their matrix multiplications later appear as `ggml_cpu_extra_compute_forward`. |
| `llama_model_get_vocab`, `llama_vocab_n_tokens` | The vocabulary object and its size (32000 for the default model), which we need to scan the logits. |

## 2. Tokenizing the prompt ([:134-138](llama_test.c#L134-L138))
★ `llama_tokenize` (×2) turns text into token ids, in two calls:
1. With no buffer it returns −(number of tokens): here −5, for `<s>` plus "Once", "upon", "a" and "time".
2. With a buffer of that size it fills in the ids.

`add_special=true` adds the BOS token `<s>`. `parse_special=true` recognizes special-token text in the prompt.

## 3. First context, sampler, batch ([:140-151](llama_test.c#L140-L151))
| Call | What it does |
|---|---|
| `llama_context_default_params()` | The context settings, which we then change: `n_ctx = n_prompt + n_predict` (KV cache size), `n_batch = n_prompt` (largest batch per call), `n_threads` / `n_threads_batch`. `n_ubatch` keeps its default of 512, so the whole prompt is one micro-batch. |
| ★ `llama_init_from_model` (#1) | Creates the inference state on top of the read-only model: KV cache, output buffers, the ggml backend scheduler and the CPU thread pool. |
| `llama_sampler_chain_init` + `llama_sampler_chain_add(llama_sampler_init_greedy())` | A sampler chain with a single greedy step, which always takes the most probable token. The output is deterministic. |
| `llama_batch_ext_init(ctx)` | The input container for `llama_process`: tokens, positions, sequence ids, and which tokens produce logits. |

`batch_set()` ([:51-60](llama_test.c#L51-L60)) fills the batch:
- `llama_batch_ext_clear` empties it.
- `llama_batch_ext_add_token(batch, seq 0, token)` adds a token.
- `llama_batch_ext_set_pos` sets the token's position.
- `llama_batch_ext_set_output_logits(batch, n-1, true)` asks for logits of the last token only.

The prompt is printed back with ★ `llama_token_to_piece` (×5): token id → text piece, "▁Once" → " Once".

## 4. Generation loop ([:157-171](llama_test.c#L157-L171))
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
  - With the ggml shim (`libtractor.ggml.so`) preloaded as well, the CPU backend underneath is recorded too: ★ `ggml_graph_compute` for each
    graph, and on every thread ★ `ggml_cpu_extra_compute_forward` (repacked matrix multiplications) or
    ★ `ggml_compute_forward_<op>` (`rms_norm_mul_fused`, `rope`, `set_rows`, …).
- ★ **`llama_sampler_sample(smpl, ctx, -1)`** runs the sampler chain on the last output's logits and returns a token.
  It calls ★ `llama_get_logits_ith` internally, which is why the trace has twice as many of those records as the
  program's own calls.
- ★ **`llama_get_logits_ith(ctx, -1)`** returns the raw scores, one per vocabulary token. The test finds the highest
  score itself and checks that the greedy sampler picked the same token.
- `llama_vocab_is_eog(id)` checks for end of generation (`</s>`).
- ★ `llama_token_to_piece` adds the new token's text (×8).

The loop stops after the 8th token without decoding it, so this phase makes 8 `llama_process` calls and 8 graph runs.

## 5. Free the first context ([:172-175](llama_test.c#L172-L175))
`llama_batch_ext_free(batch)`, then ★ `llama_free(ctx)` (#1) frees the KV cache, the scheduler and the thread pool.
The model stays loaded.

## 6. Chunked prefill in a second context ([:177-191](llama_test.c#L177-L191))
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

## 7. Cleanup ([:193-196](llama_test.c#L193-L196))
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

`run.sh` checks every count on the `calls` line exactly, except `llama_get_logits_ith`, which must be at least the
program's count. It also requires more graph runs than `llama_process` calls, which shows the chunking happened.
The `ggml_backend_sched_alloc_graph` count isn't checked: it depends on llama.cpp's graph reuse.
