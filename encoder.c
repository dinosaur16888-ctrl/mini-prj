#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "logger.h"

#define MAX_SYMBOLS 256
#define EOF_SYMBOL 256
#define MAX_NODES (2 * MAX_SYMBOLS + 1)
#define MAX_CODE_LEN 256

typedef struct {
    int symbol; // 0-255 for real symbols, EOF_SYMBOL for EOF, -1 for internal
    unsigned long long freq;
    int parent;
    int left;
    int right;
} Node;

typedef struct {
    int symbol;
    unsigned long long count;
    double prob;
    char code[MAX_CODE_LEN + 1];
    double self_info;
} CodeEntry;

static double log2_double(double x) {
    return log(x) / log(2.0);
}

/* 將 symbol 以作業要求的格式寫到 CSV 的第一欄 */
static void write_csv_symbol(FILE *fp, int symbol) {
    fputc('"', fp);
    if (symbol == EOF_SYMBOL) {
        fputs("EOF", fp);
    } else if (symbol == '\n') {
        fputs("\\n", fp);
    } else if (symbol == '\r') {
        fputs("\\r", fp);
    } else if (symbol == '\t') {
        fputs("\\t", fp);
    } else if (symbol == '"') {
        /* CSV 中的 " 以 "" 表示 */
        fputs("\"\"", fp);
    } else if (symbol >= 32 && symbol <= 126) {
        fputc(symbol, fp);
    } else {
        /* 其它非可列印字元，用 \xNN 表示 */
        fprintf(fp, "\\x%02X", symbol & 0xFF);
    }
    fputc('"', fp);
}

/* codebook 排序：先比 count，再比 symbol */
static int cmp_code_entry(const void *a, const void *b) {
    const CodeEntry *ea = (const CodeEntry *)a;
    const CodeEntry *eb = (const CodeEntry *)b;
    if (ea->count < eb->count) return -1;
    if (ea->count > eb->count) return 1;
    if (ea->symbol < eb->symbol) return -1;
    if (ea->symbol > eb->symbol) return 1;
    return 0;
}

/* O(n^2) Huffman tree 建立法（n <= 257, 足夠） */
static void build_huffman_tree(Node *nodes, int *root_index, int initial_nodes) {
    int total_nodes = initial_nodes;
    int remaining = initial_nodes;  // 未被合併的節點數 (parent == -1)

    while (remaining > 1) {
        int i1 = -1, i2 = -1;
        for (int i = 0; i < total_nodes; ++i) {
            if (nodes[i].freq == 0) continue;
            if (nodes[i].parent != -1) continue; // 已被合併
            if (i1 == -1 || nodes[i].freq < nodes[i1].freq) {
                i2 = i1;
                i1 = i;
            } else if (i2 == -1 || nodes[i].freq < nodes[i2].freq) {
                i2 = i;
            }
        }
        if (i1 == -1 || i2 == -1) break; // safety

        nodes[total_nodes].symbol = -1; // internal node
        nodes[total_nodes].freq   = nodes[i1].freq + nodes[i2].freq;
        nodes[total_nodes].left   = i1;
        nodes[total_nodes].right  = i2;
        nodes[total_nodes].parent = -1;

        nodes[i1].parent = total_nodes;
        nodes[i2].parent = total_nodes;

        total_nodes++;
        remaining--;
    }
    *root_index = total_nodes - 1;
}

/* DFS 產生 Huffman codeword */
static void generate_codes_recursive(Node *nodes,
                                     int idx,
                                     char *buffer,
                                     int depth,
                                     char codes[][MAX_CODE_LEN + 1],
                                     int *code_len) {
    if (idx < 0) return;

    /* 葉節點 */
    if (nodes[idx].left == -1 && nodes[idx].right == -1) {
        if (depth == 0) {
            /* 單一節點 edge case，給 "0" */
            buffer[0] = '0';
            depth = 1;
        }
        buffer[depth] = '\0';
        int s = nodes[idx].symbol;
        if (s >= 0 && s <= EOF_SYMBOL) {
            strcpy(codes[s], buffer);
            code_len[s] = depth;
        }
        return;
    }

    if (nodes[idx].left != -1) {
        buffer[depth] = '0';
        generate_codes_recursive(nodes, nodes[idx].left, buffer, depth + 1, codes, code_len);
    }
    if (nodes[idx].right != -1) {
        buffer[depth] = '1';
        generate_codes_recursive(nodes, nodes[idx].right, buffer, depth + 1, codes, code_len);
    }
}

int main(int argc, char **argv) {
    /* 參數檢查：程式 + 3 個檔名 */
    if (argc != 4) {
        log_error("encoder", "invalid_arguments argc=%d", argc);
        fprintf(stderr, "Usage: %s in_fn cb_fn enc_fn\n", argv[0]);
        return 1;
    }

    const char *in_fn  = argv[1];  // 輸入原始文字
    const char *cb_fn  = argv[2];  // 輸出 codebook.csv
    const char *enc_fn = argv[3];  // 輸出 encoded.bin

    log_info("encoder", "start input_file=%s cb_fn=%s enc_fn=%s", in_fn, cb_fn, enc_fn);

    /* 一次讀 input，做 histogram */
    FILE *fin = fopen(in_fn, "rb");
    if (!fin) {
        log_error("encoder", "cannot_open_input_file file=%s", in_fn);
        return 1;
    }

    unsigned long long freq[MAX_SYMBOLS] = {0};
    unsigned long long total_symbols = 0;
    int ch;

    while ((ch = fgetc(fin)) != EOF) {
        unsigned char uc = (unsigned char)ch;
        freq[uc]++;
        total_symbols++;
    }
    fclose(fin);

    if (total_symbols == 0) {
        log_error("encoder", "empty_input_file file=%s", in_fn);
        return 1;
    }

    /* 建 node 陣列（所有實際出現的 symbol + EOF） */
    int unique_symbols = 0;
    Node nodes[MAX_NODES];
    int node_count = 0;

    for (int i = 0; i < MAX_SYMBOLS; ++i) {
        if (freq[i] > 0) {
            nodes[node_count].symbol = i;
            nodes[node_count].freq   = freq[i];
            nodes[node_count].left   = -1;
            nodes[node_count].right  = -1;
            nodes[node_count].parent = -1;
            node_count++;
            unique_symbols++;
        }
    }

    /* 方法二：加入 EOF symbol */
    nodes[node_count].symbol = EOF_SYMBOL;
    nodes[node_count].freq   = 1;
    nodes[node_count].left   = -1;
    nodes[node_count].right  = -1;
    nodes[node_count].parent = -1;
    node_count++;

    log_info("encoder", "count_symbols total_symbols=%llu unique_symbols=%d",
             (unsigned long long)total_symbols, unique_symbols);

    int root_index = -1;
    build_huffman_tree(nodes, &root_index, node_count);
    log_info("encoder", "build_histogram done");
    log_info("encoder", "build_huffman_tree done");

    /* 產生每個 symbol 的 codeword */
    char codes[EOF_SYMBOL + 1][MAX_CODE_LEN + 1];
    int  code_len[EOF_SYMBOL + 1];
    for (int i = 0; i <= EOF_SYMBOL; ++i) {
        codes[i][0] = '\0';
        code_len[i] = 0;
    }
    char buffer[MAX_CODE_LEN + 1];
    generate_codes_recursive(nodes, root_index, buffer, 0, codes, code_len);

    /* 建 codebook entries */
    unsigned long long total_with_eof = total_symbols + 1;
    int entry_count = 0;
    CodeEntry entries[MAX_SYMBOLS + 1];

    for (int i = 0; i < MAX_SYMBOLS; ++i) {
        if (freq[i] > 0) {
            entries[entry_count].symbol = i;
            entries[entry_count].count  = freq[i];
            entries[entry_count].prob   = (double)freq[i] / (double)total_with_eof;
            strncpy(entries[entry_count].code, codes[i], MAX_CODE_LEN);
            entries[entry_count].code[MAX_CODE_LEN] = '\0';
            entries[entry_count].self_info =
                log2_double(1.0 / entries[entry_count].prob);
            entry_count++;
        }
    }
    /* EOF 也寫進 codebook */
    entries[entry_count].symbol = EOF_SYMBOL;
    entries[entry_count].count  = 1;
    entries[entry_count].prob   = 1.0 / (double)total_with_eof;
    strncpy(entries[entry_count].code, codes[EOF_SYMBOL], MAX_CODE_LEN);
    entries[entry_count].code[MAX_CODE_LEN] = '\0';
    entries[entry_count].self_info =
        log2_double(1.0 / entries[entry_count].prob);
    entry_count++;

    /* 計算 metrics */
    double fixed_bps = 0.0;
    if (unique_symbols > 0) {
        int bits = 0;
        int u = unique_symbols;
        while ((1 << bits) < u) bits++;
        fixed_bps = (double)bits;
    }

    double entropy_bps = 0.0;
    double huffman_bps = 0.0;
    for (int i = 0; i < entry_count; ++i) {
        double p = entries[i].prob;
        if (p > 0) {
            entropy_bps += p * log2_double(1.0 / p);
        }
        huffman_bps += p * (double)strlen(entries[i].code);
    }

    double total_bits_fixed   = fixed_bps * (double)total_with_eof;
    double total_bits_huffman = 0.0;
    for (int i = 0; i < entry_count; ++i) {
        total_bits_huffman +=
            (double)entries[i].count * (double)strlen(entries[i].code);
    }

    double compression_ratio  = 0.0;
    double compression_factor = 0.0;
    double saving_percentage  = 0.0;
    if (total_bits_huffman > 0.0) {
        compression_ratio  = total_bits_fixed / total_bits_huffman;
        compression_factor = total_bits_huffman / total_bits_fixed;
        saving_percentage  = 1.0 - compression_factor;
    }

    /* codebook.csv 排序並輸出 */
    qsort(entries, entry_count, sizeof(CodeEntry), cmp_code_entry);

    FILE *fcb = fopen(cb_fn, "w");
    if (!fcb) {
        log_error("encoder", "cannot_open_codebook file=%s", cb_fn);
        return 1;
    }
    for (int i = 0; i < entry_count; ++i) {
        write_csv_symbol(fcb, entries[i].symbol);
        fprintf(fcb, ",%llu,%.15f,\"%s\",%.15f\n",
                (unsigned long long)entries[i].count,
                entries[i].prob,
                entries[i].code,
                entries[i].self_info);
    }
    fclose(fcb);
    log_info("encoder", "generate_codebook output_codebook=%s", cb_fn);

    /* 第二次讀 input，把真正 bitstream 寫出來 */
    fin = fopen(in_fn, "rb");
    if (!fin) {
        log_error("encoder", "cannot_reopen_input_file file=%s", in_fn);
        return 1;
    }
    FILE *fenc = fopen(enc_fn, "wb");
    if (!fenc) {
        fclose(fin);
        log_error("encoder", "cannot_open_encoded_output file=%s", enc_fn);
        return 1;
    }

    unsigned char out_byte = 0;
    int bit_count = 0;

    /* 把每個字元的 code 依序塞入 out_byte */
    while ((ch = fgetc(fin)) != EOF) {
        unsigned char uc = (unsigned char)ch;
        char *code = codes[uc];
        for (int i = 0; code[i] != '\0'; ++i) {
            out_byte = (out_byte << 1) | (code[i] == '1' ? 1 : 0);
            bit_count++;
            if (bit_count == 8) {
                fputc(out_byte, fenc);
                out_byte = 0;
                bit_count = 0;
            }
        }
    }

    /* 最後加上 EOF symbol 的編碼 */
    char *eof_code = codes[EOF_SYMBOL];
    for (int i = 0; eof_code[i] != '\0'; ++i) {
        out_byte = (out_byte << 1) | (eof_code[i] == '1' ? 1 : 0);
        bit_count++;
        if (bit_count == 8) {
            fputc(out_byte, fenc);
            out_byte = 0;
            bit_count = 0;
        }
    }

    /* 尾端不足 8 bits 的部分補 0 */
    if (bit_count > 0) {
        out_byte <<= (8 - bit_count);
        fputc(out_byte, fenc);
    }

    fclose(fin);
    fclose(fenc);
    log_info("encoder", "encode_to_bitstream output_encoded=%s", enc_fn);

    /* metrics: summary log */
    log_info("metrics",
             "summary input_file=%s output_codebook=%s output_encoded=%s "
             "num_symbols=%llu unique_symbols=%d "
             "fixed_code_bits_per_symbol=%.15f "
             "entropy_bits_per_symbol=%.15f "
             "perplexity=%.15f "
             "huffman_bits_per_symbol=%.15f "
             "total_bits_fixed=%.15f "
             "total_bits_huffman=%.15f "
             "compression_ratio=%.15f "
             "compression_factor=%.15f "
             "saving_percentage=%.15f",
             in_fn,
             cb_fn,
             enc_fn,
             (unsigned long long)total_symbols,
             unique_symbols,
             fixed_bps,
             entropy_bps,
             pow(2.0, entropy_bps),
             huffman_bps,
             total_bits_fixed,
             total_bits_huffman,
             compression_ratio,
             compression_factor,
             saving_percentage);

    log_info("encoder", "finish status=ok");
    return 0;
}
