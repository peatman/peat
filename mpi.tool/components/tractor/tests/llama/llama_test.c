/* llama.cpp test for the tractor llama.cpp class (libtractor.llama.so or a core with LLAMA_PARSE=on).
 *   llama_test <model.gguf> [tokens] [threads]
 * Built plain it is one process (the usual llama.cpp application: core + shim, trace tractor_t_<pid>.*);
 * built with -DUSE_MPI every MPI rank runs the same (MPI layer + shim, trace tractor_t.*.<rank>).
 * Every rank (the process) loads the model on the CPU, tokenizes a prompt, decodes it and generates <tokens> tokens greedily
 * (llama_process with LLAMA_PROCESS_TYPE_DECODE), then decodes the prompt again in a second context with n_ubatch = 2:
 * llama_process splits it into micro-batches of 2 tokens (chunked prefill, one graph run each), and the first
 * generated token must come out once more. Each sampled token is checked against the argmax of llama_get_logits_ith.
 * The ranks compare their texts (greedy sampling on the same model: all must be equal), rank 0 prints the text.
 * Each rank prints the number of calls it made itself of every wrapped llama.cpp function, and the number of graph
 * runs (ggml_backend_sched_graph_compute_async) its llama_process calls must make, one per micro-batch:
 *   calls <rank>: <function>=<count> ...
 * run.sh compares them with the records of the rank's trace. Exits non-zero on any failure. */
#ifdef USE_MPI
#include <mpi.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "llama.h"

#define MAX_TEXT 8192

static const char *prompt = "Once upon a time";

/* the calls of the wrapped functions this program makes */
enum { C_LOAD, C_INIT, C_TOKENIZE, C_PROCESS, C_LOGITS, C_SAMPLE, C_PIECE, C_FREE, C_MODEL_FREE, C_GRAPHS, C_NUM };
static const char *call_names[C_NUM] = { "llama_model_load_from_file", "llama_init_from_model", "llama_tokenize",
    "llama_process", "llama_get_logits_ith", "llama_sampler_sample", "llama_token_to_piece", "llama_free", "llama_model_free",
    "ggml_backend_sched_graph_compute_async" /* not called here: the graph runs inside llama_process */ };
static int calls[C_NUM];

static int rank;

static void quiet_log(enum ggml_log_level level, const char *text, void *user_data)
{
    (void)user_data;
    if (level == GGML_LOG_LEVEL_ERROR) fprintf(stderr, "[%d] %s", rank, text);
}

static void fail(const char *what)
{
    fprintf(stderr, "[%d] llama_test: %s\n", rank, what);
#ifdef USE_MPI
    MPI_Abort(MPI_COMM_WORLD, 1);
#endif
    exit(1);
}

/* the batch holds tokens[0..n) at positions pos0.., logits for the last one */
static void batch_set(struct llama_batch_ext *batch, const llama_token *tokens, int n, llama_pos pos0)
{
    llama_batch_ext_clear(batch);
    for (int i = 0; i < n; i++) {
        llama_pos pos = pos0 + i;
        int idx = llama_batch_ext_add_token(batch, 0, tokens[i]);
        if (idx < 0 || !llama_batch_ext_set_pos(batch, idx, &pos)) fail("llama_batch_ext_add_token");
    }
    llama_batch_ext_set_output_logits(batch, n - 1, true);
}

/* decode n tokens: one graph run per micro-batch of n_ubatch tokens */
static void decode(struct llama_context *ctx, struct llama_batch_ext *batch, int n)
{
    int ub = llama_n_ubatch(ctx);
    calls[C_PROCESS]++;
    calls[C_GRAPHS] += (n + ub - 1) / ub;
    if (llama_process(ctx, LLAMA_PROCESS_TYPE_DECODE, batch) != 0) fail("llama_process failed");
}

/* greedy sample of the last output; the argmax of the logits must be the same token */
static llama_token sample(struct llama_sampler *smpl, struct llama_context *ctx, int n_vocab)
{
    calls[C_SAMPLE]++;
    llama_token id = llama_sampler_sample(smpl, ctx, -1);
    calls[C_LOGITS]++;
    const float *logits = llama_get_logits_ith(ctx, -1);
    if (!logits) fail("llama_get_logits_ith returned NULL");
    llama_token best = 0;
    for (int i = 1; i < n_vocab; i++)
        if (logits[i] > logits[best]) best = i;
    if (best != id) {
        fprintf(stderr, "[%d] sampled token %d, argmax of the logits %d\n", rank, id, best);
        fail("greedy sampler and logits disagree");
    }
    return id;
}

static void append_piece(const struct llama_vocab *vocab, llama_token id, char *text)
{
    char buf[256];
    calls[C_PIECE]++;
    int n = llama_token_to_piece(vocab, id, buf, sizeof(buf), 0, true);
    if (n < 0) fail("llama_token_to_piece");
    size_t len = strlen(text);
    if (len + n >= MAX_TEXT) fail("text too long");
    memcpy(text + len, buf, n);
    text[len + n] = 0;
}

int main(int argc, char **argv)
{
#ifdef USE_MPI
    int size;
    MPI_Init(&argc, &argv);
    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    MPI_Comm_size(MPI_COMM_WORLD, &size);
#endif
    if (argc < 2) {
        if (rank == 0) fprintf(stderr, "usage: %s <model.gguf> [tokens] [threads]\n", argv[0]);
#ifdef USE_MPI
        MPI_Finalize();
#endif
        return 2;
    }
    const char *model_path = argv[1];
    int n_predict = argc > 2 ? atoi(argv[2]) : 8;
    int n_threads = argc > 3 ? atoi(argv[3]) : 2;
    if (n_predict < 1 || n_threads < 1) fail("bad arguments");

    llama_log_set(quiet_log, NULL);
    llama_backend_init();

    struct llama_model_params mparams = llama_model_default_params();
    mparams.n_gpu_layers = 0; /* CPU only: same results on every rank */
    calls[C_LOAD]++;
    struct llama_model *model = llama_model_load_from_file(model_path, mparams);
    if (!model) fail("unable to load the model");
    const struct llama_vocab *vocab = llama_model_get_vocab(model);
    int n_vocab = llama_vocab_n_tokens(vocab);

    /* the size query (negative result) and the real tokenization */
    calls[C_TOKENIZE]++;
    int n_prompt = -llama_tokenize(vocab, prompt, strlen(prompt), NULL, 0, true, true);
    if (n_prompt <= 0) fail("llama_tokenize size query");
    llama_token *tokens = malloc(n_prompt * sizeof(llama_token));
    calls[C_TOKENIZE]++;
    if (llama_tokenize(vocab, prompt, strlen(prompt), tokens, n_prompt, true, true) != n_prompt) fail("llama_tokenize");

    struct llama_context_params cparams = llama_context_default_params();
    cparams.n_ctx = n_prompt + n_predict;
    cparams.n_batch = n_prompt;
    cparams.n_threads = n_threads;
    cparams.n_threads_batch = n_threads;
    calls[C_INIT]++;
    struct llama_context *ctx = llama_init_from_model(model, cparams);
    if (!ctx) fail("unable to create the context");

    struct llama_sampler *smpl = llama_sampler_chain_init(llama_sampler_chain_default_params());
    llama_sampler_chain_add(smpl, llama_sampler_init_greedy());
    struct llama_batch_ext *batch = llama_batch_ext_init(ctx);

    static char text[MAX_TEXT];
    text[0] = 0;
    for (int i = 0; i < n_prompt; i++) append_piece(vocab, tokens[i], text);

    /* the prompt, then one token at a time */
    batch_set(batch, tokens, n_prompt, 0);
    decode(ctx, batch, n_prompt);
    llama_pos pos = n_prompt;
    llama_token first = -1;
    int generated = 0;
    for (;;) {
        llama_token id = sample(smpl, ctx, n_vocab);
        if (first < 0) first = id;
        if (llama_vocab_is_eog(vocab, id)) break;
        append_piece(vocab, id, text);
        if (++generated == n_predict) break;
        batch_set(batch, &id, 1, pos++);
        decode(ctx, batch, 1);
    }

    llama_batch_ext_free(batch);
    calls[C_FREE]++;
    llama_free(ctx);

    /* chunked prefill: the prompt again in a new context (empty KV cache) with micro-batches of 2 tokens; n_ubatch
     * is fixed when the context is created. The same first token must come out. */
    cparams.n_ubatch = 2;
    calls[C_INIT]++;
    ctx = llama_init_from_model(model, cparams);
    if (!ctx) fail("unable to create the chunked-prefill context");
    if (llama_n_ubatch(ctx) != 2) fail("chunked-prefill context: n_ubatch is not 2");
    batch = llama_batch_ext_init(ctx);
    llama_sampler_reset(smpl);
    batch_set(batch, tokens, n_prompt, 0);
    decode(ctx, batch, n_prompt);
    if (sample(smpl, ctx, n_vocab) != first) fail("chunked prefill of the prompt gives another first token");
    llama_batch_ext_free(batch);
    calls[C_FREE]++;
    llama_free(ctx);

    llama_sampler_free(smpl);
    calls[C_MODEL_FREE]++;
    llama_model_free(model);
    llama_backend_free();
    free(tokens);

#ifdef USE_MPI
    /* all ranks must have generated the same text */
    int len = strlen(text) + 1, max_len, status = 0;
    MPI_Allreduce(&len, &max_len, 1, MPI_INT, MPI_MAX, MPI_COMM_WORLD);
    char *all = rank == 0 ? malloc((size_t)max_len * size) : NULL;
    MPI_Gather(text, max_len, MPI_CHAR, all, max_len, MPI_CHAR, 0, MPI_COMM_WORLD);
    if (rank == 0) {
        printf("text: %s\n", text);
        for (int r = 1; r < size; r++)
            if (strcmp(all + (size_t)r * max_len, text) != 0) {
                printf("rank %d generated another text: %s\n", r, all + (size_t)r * max_len);
                status = 1;
            }
        free(all);
    }
    MPI_Bcast(&status, 1, MPI_INT, 0, MPI_COMM_WORLD);

    /* the call counts, in rank order */
    for (int r = 0; r < size; r++) {
        if (r == rank) {
            printf("calls %d:", rank);
            for (int c = 0; c < C_NUM; c++) printf(" %s=%d", call_names[c], calls[c]);
            printf("\n");
            fflush(stdout);
        }
        MPI_Barrier(MPI_COMM_WORLD);
    }
    MPI_Finalize();
#else
    printf("text: %s\n", text);
    printf("calls 0:");
    for (int c = 0; c < C_NUM; c++) printf(" %s=%d", call_names[c], calls[c]);
    printf("\n");
    int status = 0;
#endif
    return status;
}
