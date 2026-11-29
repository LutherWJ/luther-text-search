#define _POSIX_C_SOURCE 200809L
#include "text_search.h"
#include <dirent.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif defined(__linux__) || defined(__GLIBC__)
#include <malloc.h>
#define HAS_MALLINFO2 1
#endif

#define DEFAULT_WARMUP_ITERS 2000
#define DEFAULT_BENCH_ITERS  50000
#define DEFAULT_DOCS_DIR     "docs"

typedef struct {
    char *name;
    char *content;
    size_t size;
} DocEntry;

typedef struct {
    DocEntry *entries;
    size_t count;
    size_t capacity;
    size_t total_bytes;
} DocCorpus;

static uint64_t get_time_ns(void) {
#if defined(_WIN32)
    LARGE_INTEGER freq, count;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&count);
    return (uint64_t)((count.QuadPart * 1000000000ULL) / freq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
#endif
}

#ifdef HAS_MALLINFO2
static size_t get_heap_usage(void) {
    struct mallinfo2 mi = mallinfo2();
    return (size_t)mi.uordblks + (size_t)mi.hblkhd;
}
#endif

static size_t get_file_size(FILE *fp) {
    fseek(fp, 0L, SEEK_END);
    long size = ftell(fp);
    rewind(fp);
    return (size > 0) ? (size_t)size : 0;
}

static DocCorpus *load_corpus(const char *dir_path) {
    DIR *dir = opendir(dir_path);
    if (!dir) {
        fprintf(stderr, "Error: Could not open directory '%s'\n", dir_path);
        return NULL;
    }

    DocCorpus *corpus = malloc(sizeof(DocCorpus));
    corpus->count = 0;
    corpus->capacity = 16;
    corpus->total_bytes = 0;
    corpus->entries = malloc(corpus->capacity * sizeof(DocEntry));

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') {
            continue;
        }

        char filepath[1024];
        snprintf(filepath, sizeof(filepath), "%s/%s", dir_path, entry->d_name);
        FILE *fp = fopen(filepath, "rb");
        if (!fp) {
            continue;
        }

        size_t size = get_file_size(fp);
        char *buffer = malloc(size + 1);
        if (!buffer) {
            fclose(fp);
            continue;
        }

        size_t read_bytes = fread(buffer, 1, size, fp);
        buffer[read_bytes] = '\0';
        fclose(fp);

        if (corpus->count >= corpus->capacity) {
            corpus->capacity *= 2;
            corpus->entries = realloc(corpus->entries, corpus->capacity * sizeof(DocEntry));
        }

        corpus->entries[corpus->count].name = strdup(entry->d_name);
        corpus->entries[corpus->count].content = buffer;
        corpus->entries[corpus->count].size = read_bytes;
        corpus->total_bytes += read_bytes;
        corpus->count++;
    }

    closedir(dir);
    return corpus;
}

static void free_corpus(DocCorpus *corpus) {
    if (!corpus)
        return;
    for (size_t i = 0; i < corpus->count; i++) {
        free(corpus->entries[i].name);
        free(corpus->entries[i].content);
    }
    free(corpus->entries);
    free(corpus);
}

static void populate_index(TextSearchIndex *tsi, const DocCorpus *corpus, size_t replications) {
    for (size_t rep = 0; rep < replications; rep++) {
        for (size_t i = 0; i < corpus->count; i++) {
            char doc_name[512];
            if (replications == 1) {
                snprintf(doc_name, sizeof(doc_name), "%s", corpus->entries[i].name);
            } else {
                snprintf(doc_name, sizeof(doc_name), "%s#%zu", corpus->entries[i].name, rep + 1);
            }
            tsi_index_document(tsi, doc_name, corpus->entries[i].content);
        }
    }
}

// Result verification to ensure builder (is_final=false) and flatmap (is_final=true) produce identical results
static bool verify_results(const char *query, const TextSearchResult *res_builder, const TextSearchResult *res_final) {
    if (res_builder == NULL && res_final == NULL) {
        return true;
    }
    if (res_builder == NULL || res_final == NULL) {
        printf("  [VERIFY FAIL] '%s': builder=%p, final=%p\n", query, (void *)res_builder, (void *)res_final);
        return false;
    }

    if (res_builder->match_count != res_final->match_count) {
        printf("  [VERIFY FAIL] '%s': match_count builder=%zu vs final=%zu\n", query, res_builder->match_count,
               res_final->match_count);
        return false;
    }

    for (size_t i = 0; i < res_builder->match_count; i++) {
        const TextSearchMatch *mb = &res_builder->matches[i];
        const TextSearchMatch *mf = &res_final->matches[i];

        if (mb->doc_id != mf->doc_id) {
            printf("  [VERIFY FAIL] '%s' match %zu: doc_id builder=%u vs final=%u\n", query, i, mb->doc_id, mf->doc_id);
            return false;
        }

        if (strcmp(mb->doc_name, mf->doc_name) != 0) {
            printf("  [VERIFY FAIL] '%s' match %zu: doc_name builder='%s' vs final='%s'\n", query, i, mb->doc_name,
                   mf->doc_name);
            return false;
        }

        if (mb->offset_count != mf->offset_count) {
            printf("  [VERIFY FAIL] '%s' match %zu: offset_count builder=%zu vs final=%zu\n", query, i,
                   mb->offset_count, mf->offset_count);
            return false;
        }

        for (size_t j = 0; j < mb->offset_count; j++) {
            if (mb->offsets[j] != mf->offsets[j]) {
                printf("  [VERIFY FAIL] '%s' match %zu offset %zu: builder=%lu vs final=%lu\n", query, i, j,
                       (unsigned long)mb->offsets[j], (unsigned long)mf->offsets[j]);
                return false;
            }
        }
    }

    return true;
}

typedef struct {
    const char *query;
    const char *category;
} TestCase;

static const TestCase TEST_CASES[] = {
    { "a", "High Frequency (common word)" },
    { "the", "High frequency (common word)" },
    { "user", "High frequency (domain term)" },
    { "security", "High Frequency (domain term)" },
    { "client", "High Frequency" },
    { "node", "Medium frequency" },
    { "search", "Medium frequency" },
    { "gabber", "Low frequency (single occurrence)" },
    { "lol", "Low frequency (multi occurrence)" },
    { "supercalifragilistic", "Miss (word not in index)" },
    { "nonexistentword123", "Miss (word not in index)" },
};

static const size_t NUM_TEST_CASES = sizeof(TEST_CASES) / sizeof(TEST_CASES[0]);

int main(int argc, char **argv) {
    const char *docs_dir = DEFAULT_DOCS_DIR;
    size_t bench_iters = DEFAULT_BENCH_ITERS;
    size_t replications = 1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) {
            docs_dir = argv[++i];
        } else if (strcmp(argv[i], "--iters") == 0 && i + 1 < argc) {
            bench_iters = (size_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--reps") == 0 && i + 1 < argc) {
            replications = (size_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--dir <docs_path>] [--iters <num>] [--reps <multiplier>]\n", argv[0]);
            printf("  --dir    Path to documents directory (default: 'docs')\n");
            printf("  --iters  Iterations per benchmark query (default: %d)\n", DEFAULT_BENCH_ITERS);
            printf("  --reps   Replication count for scaling index corpus (default: 1)\n");
            return 0;
        }
    }

    printf("================================================================================\n");
    printf("         Text Search Benchmark: Builder (is_final=false) vs Flatmap (is_final=true)\n");
    printf("================================================================================\n");
    printf("Loading corpus from: '%s' ...\n", docs_dir);

    DocCorpus *corpus = load_corpus(docs_dir);
    if (!corpus || corpus->count == 0) {
        fprintf(stderr, "Failed to load documents from '%s'.\n", docs_dir);
        free_corpus(corpus);
        return 1;
    }

    printf("Loaded %zu document(s), total raw size: %zu bytes (~%.2f KB)\n", corpus->count, corpus->total_bytes,
           (double)corpus->total_bytes / 1024.0);
    if (replications > 1) {
        printf("Corpus scaled by %zu replications (%zu effective docs, ~%.2f KB)\n", replications,
               corpus->count * replications, (double)(corpus->total_bytes * replications) / 1024.0);
    }

    // Create Builder index (is_final = false)
    printf("Indexing into builder index (is_final = false)...\n");
#ifdef HAS_MALLINFO2
    size_t heap_before_builder = get_heap_usage();
#endif
    uint64_t t0 = get_time_ns();
    TextSearchIndex *tsi_builder = tsi_create();
    populate_index(tsi_builder, corpus, replications);
    uint64_t t_builder_build = get_time_ns() - t0;
#ifdef HAS_MALLINFO2
    size_t heap_after_builder = get_heap_usage();
    size_t mem_builder = (heap_after_builder > heap_before_builder) ? (heap_after_builder - heap_before_builder) : 0;
#endif
    printf("  Builder index created in %.2f ms\n", (double)t_builder_build / 1e6);

    // Create Finalized index (is_final = true)
    printf("Indexing into finalized index (is_final = true)...\n");
#ifdef HAS_MALLINFO2
    size_t heap_before_final = get_heap_usage();
#endif
    t0 = get_time_ns();
    TextSearchIndex *tsi_final = tsi_create();
    populate_index(tsi_final, corpus, replications);
    uint64_t t_final_build = get_time_ns() - t0;

    t0 = get_time_ns();
    TsiStatus finalize_status = tsi_finalize(tsi_final);
    uint64_t t_finalize = get_time_ns() - t0;
#ifdef HAS_MALLINFO2
    size_t heap_after_final = get_heap_usage();
    size_t mem_final = (heap_after_final > heap_before_final) ? (heap_after_final - heap_before_final) : 0;
#endif
    if (finalize_status != TSI_SUCCESS) {
        fprintf(stderr, "tsi_finalize failed with error code %d\n", finalize_status);
        tsi_destroy(tsi_builder);
        tsi_destroy(tsi_final);
        free_corpus(corpus);
        return 1;
    }
    printf("  Final index created in %.2f ms + finalization in %.2f ms (total: %.2f ms)\n", (double)t_final_build / 1e6,
           (double)t_finalize / 1e6, (double)(t_final_build + t_finalize) / 1e6);

#ifdef HAS_MALLINFO2
    printf("\n--- Step 1: Memory Consumption Comparison ---\n");
    size_t effective_raw_bytes = corpus->total_bytes * replications;
    double raw_kb = (double)effective_raw_bytes / 1024.0;
    double builder_kb = (double)mem_builder / 1024.0;
    double final_kb = (double)mem_final / 1024.0;
    double savings_pct = (mem_builder > 0) ? (100.0 * (1.0 - (double)mem_final / (double)mem_builder)) : 0.0;
    double ratio = (mem_final > 0) ? ((double)mem_builder / (double)mem_final) : 0.0;

    printf("  Raw Text Corpus:       %10.2f KB\n", raw_kb);
    printf("  Builder Index Heap:    %10.2f KB  (%5.2fx raw text)\n", builder_kb,
           raw_kb > 0 ? builder_kb / raw_kb : 0.0);
    printf("  Finalized Flatmap:     %10.2f KB  (%5.2fx raw text)\n", final_kb, raw_kb > 0 ? final_kb / raw_kb : 0.0);
    printf("  Memory Reduction:      %10.1f%%   (Flatmap uses %.2fx less RAM)\n", savings_pct, ratio);
#endif

    // Step 2: Verification Pass
    printf("\n--- Step 2: Search Results Verification ---\n");
    bool all_verified = true;
    for (size_t i = 0; i < NUM_TEST_CASES; i++) {
        const char *q = TEST_CASES[i].query;
        TextSearchResult *rb = tsi_search_word(tsi_builder, q);
        TextSearchResult *rf = tsi_search_word(tsi_final, q);

        bool match = verify_results(q, rb, rf);
        if (!match) {
            all_verified = false;
        } else {
            size_t count = rb ? rb->match_count : 0;
            printf("  [PASS] Query '%s' -> %zu document match(es)\n", q, count);
        }

        tsi_free_result(rb);
        tsi_free_result(rf);
    }

    if (!all_verified) {
        printf("\n[WARNING] Some results mismatched between builder and finalized index!\n\n");
    } else {
        printf("\n[SUCCESS] 100%% result parity verified between builder and finalized index.\n\n");
    }

    // Step 3: Microbenchmarks for individual queries
    printf("--- Step 3: Individual Query Performance (%zu iterations per query) ---\n\n", bench_iters);
    printf("%-22s %-6s %12s %12s %14s %14s %10s\n", "Query", "Match", "Builder(ns)", "Final(ns)", "Builder(QPS)",
           "Final(QPS)", "Speedup");
    printf("----------------------------------------------------------------------------------------------------\n");

    for (size_t i = 0; i < NUM_TEST_CASES; i++) {
        const char *q = TEST_CASES[i].query;

        // Warm up builder
        for (size_t w = 0; w < DEFAULT_WARMUP_ITERS; w++) {
            TextSearchResult *r = tsi_search_word(tsi_builder, q);
            tsi_free_result(r);
        }

        // Measure builder
        uint64_t start_b = get_time_ns();
        for (size_t it = 0; it < bench_iters; it++) {
            TextSearchResult *r = tsi_search_word(tsi_builder, q);
            tsi_free_result(r);
        }
        uint64_t dur_b = get_time_ns() - start_b;

        // Warm up finalized
        for (size_t w = 0; w < DEFAULT_WARMUP_ITERS; w++) {
            TextSearchResult *r = tsi_search_word(tsi_final, q);
            tsi_free_result(r);
        }

        // Measure finalized
        uint64_t start_f = get_time_ns();
        for (size_t it = 0; it < bench_iters; it++) {
            TextSearchResult *r = tsi_search_word(tsi_final, q);
            tsi_free_result(r);
        }
        uint64_t dur_f = get_time_ns() - start_f;

        double avg_b_ns = (double)dur_b / (double)bench_iters;
        double avg_f_ns = (double)dur_f / (double)bench_iters;
        double qps_b = ((double)bench_iters / ((double)dur_b / 1e9));
        double qps_f = ((double)bench_iters / ((double)dur_f / 1e9));
        double speedup = avg_b_ns / avg_f_ns;

        // Get match count for table display
        TextSearchResult *r_sample = tsi_search_word(tsi_final, q);
        size_t match_count = r_sample ? r_sample->match_count : 0;
        tsi_free_result(r_sample);

        printf("%-22s %-6zu %12.1f %12.1f %14.0f %14.0f %9.2fx\n", q, match_count, avg_b_ns, avg_f_ns, qps_b, qps_f,
               speedup);
    }

    // Step 4: Mixed Workload Benchmark
    printf("\n--- Step 4: Mixed Multi-Query Throughput Benchmark ---\n");
    size_t mixed_total = bench_iters * 2;
    printf("Running %zu mixed queries cycling across all test cases...\n", mixed_total);

    // Warm-up mixed
    for (size_t w = 0; w < DEFAULT_WARMUP_ITERS; w++) {
        const char *q = TEST_CASES[w % NUM_TEST_CASES].query;
        TextSearchResult *rb = tsi_search_word(tsi_builder, q);
        TextSearchResult *rf = tsi_search_word(tsi_final, q);
        tsi_free_result(rb);
        tsi_free_result(rf);
    }

    // Benchmark builder mixed
    uint64_t start_mb = get_time_ns();
    for (size_t it = 0; it < mixed_total; it++) {
        const char *q = TEST_CASES[it % NUM_TEST_CASES].query;
        TextSearchResult *r = tsi_search_word(tsi_builder, q);
        tsi_free_result(r);
    }
    uint64_t dur_mb = get_time_ns() - start_mb;

    // Benchmark finalized mixed
    uint64_t start_mf = get_time_ns();
    for (size_t it = 0; it < mixed_total; it++) {
        const char *q = TEST_CASES[it % NUM_TEST_CASES].query;
        TextSearchResult *r = tsi_search_word(tsi_final, q);
        tsi_free_result(r);
    }
    uint64_t dur_mf = get_time_ns() - start_mf;

    double mixed_avg_b = (double)dur_mb / (double)mixed_total;
    double mixed_avg_f = (double)dur_mf / (double)mixed_total;
    double mixed_qps_b = (double)mixed_total / ((double)dur_mb / 1e9);
    double mixed_qps_f = (double)mixed_total / ((double)dur_mf / 1e9);
    double mixed_speedup = mixed_avg_b / mixed_avg_f;

    printf("  Builder (is_final=false): Total time = %7.2f ms | Avg = %7.1f ns/op | QPS = %10.0f\n",
           (double)dur_mb / 1e6, mixed_avg_b, mixed_qps_b);
    printf("  Final   (is_final=true):  Total time = %7.2f ms | Avg = %7.1f ns/op | QPS = %10.0f\n",
           (double)dur_mf / 1e6, mixed_avg_f, mixed_qps_f);
    printf("  Speedup of Flatmap over Builder: %.2fx faster\n", mixed_speedup);
    printf("================================================================================\n");

    tsi_destroy(tsi_builder);
    tsi_destroy(tsi_final);
    free_corpus(corpus);
    return 0;
}
