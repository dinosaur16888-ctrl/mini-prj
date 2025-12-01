#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "logger.h"

#define MAX_SYMBOLS 256
#define EOF_SYMBOL 256

typedef struct DNode {
    int symbol;             // -1: 非葉節點, 0–255 or EOF_SYMBOL: 葉節點
    struct DNode *zero;     // bit 0
    struct DNode *one;      // bit 1
} DNode;

static DNode *new_node(void) {
    DNode *n = (DNode *)malloc(sizeof(DNode));
    if (!n) return NULL;
    n->symbol = -1;
    n->zero   = NULL;
    n->one    = NULL;
    return n;
}

/* 解析 codebook 每一行，建 decoding tree */
static int parse_line_and_insert(const char *line, DNode *root, int *entry_count) {
    /* 找第一個 symbol 的 "..." */
    const char *p1 = strchr(line, '"');
    if (!p1) return 0;
    const char *p2 = strchr(p1 + 1, '"');
    if (!p2) return 0;

    char   symbol_str[32];
    size_t sym_len = (size_t)(p2 - p1 - 1);
    if (sym_len >= sizeof(symbol_str)) sym_len = sizeof(symbol_str) - 1;
    memcpy(symbol_str, p1 + 1, sym_len);
    symbol_str[sym_len] = '\0';

    int symbol_val;
    if (strcmp(symbol_str, "EOF") == 0) {
        symbol_val = EOF_SYMBOL;
    } else if (strcmp(symbol_str, "\\n") == 0) {
        symbol_val = '\n';
    } else if (strcmp(symbol_str, "\\r") == 0) {
        symbol_val = '\r';
    } else if (strcmp(symbol_str, "\\t") == 0) {
        symbol_val = '\t';
    } else if (strncmp(symbol_str, "\\x", 2) == 0 && sym_len == 4) {
        /* \xNN 形式 */
        int v = 0;
        sscanf(symbol_str + 2, "%x", &v);
        symbol_val = v & 0xFF;
    } else if (sym_len == 0) {
        return 0;
    } else {
        symbol_val = (unsigned char)symbol_str[0];
    }

    /* 找 codeword：第二個 "..."（在 codeword 欄位） */
    const char *q1 = strchr(p2 + 1, '"');
    if (!q1) return 0;
    const char *q2 = strchr(q1 + 1, '"');
    if (!q2) return 0;

    char   code_str[512];
    size_t code_len = (size_t)(q2 - q1 - 1);
    if (code_len >= sizeof(code_str)) code_len = sizeof(code_str) - 1;
    memcpy(code_str, q1 + 1, code_len);
    code_str[code_len] = '\0';

    /* 將 codeword 插入 Huffman decoding tree */
    DNode *node = root;
    for (size_t i = 0; i < code_len; ++i) {
        char b = code_str[i];
        if (b == '0') {
            if (!node->zero) {
                node->zero = new_node();
                if (!node->zero) return -1;
            }
            node = node->zero;
        } else if (b == '1') {
            if (!node->one) {
                node->one = new_node();
                if (!node->one) return -1;
            }
            node = node->one;
        } else {
            /* 不是 0/1，代表 codebook 有問題 */
            return -1;
        }
    }
    node->symbol = symbol_val;
    (*entry_count)++;
    return 1;
}

static void free_tree(DNode *node) {
    if (!node) return;
    free_tree(node->zero);
    free_tree(node->one);
    free(node);
}

int main(int argc, char **argv) {
    /* 作業要求的參數順序：out_fn cb_fn enc_fn */
    if (argc != 4) {
        log_error("decoder", "invalid_arguments argc=%d", argc);
        fprintf(stderr, "Usage: %s out_fn cb_fn enc_fn\n", argv[0]);
        return 1;
    }

    const char *out_fn = argv[1];
    const char *cb_fn  = argv[2];
    const char *enc_fn = argv[3];

    log_info("decoder",
             "start input_encoded=%s input_codebook=%s output_file=%s",
             enc_fn, cb_fn, out_fn);

    /* 讀取 codebook，建立 decoding tree */
    FILE *fcb = fopen(cb_fn, "r");
    if (!fcb) {
        log_error("decoder", "cannot_open_codebook file=%s", cb_fn);
        return 1;
    }

    DNode *root = new_node();
    if (!root) {
        fclose(fcb);
        log_error("decoder", "memory_allocation_failed");
        return 1;
    }

    char line[1024];
    int  entries = 0;
    while (fgets(line, sizeof(line), fcb)) {
        /* 跳過空行 / 全空白行 */
        int only_ws = 1;
        for (char *p = line; *p; ++p) {
            if (*p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
                only_ws = 0;
                break;
            }
        }
        if (only_ws) continue;

        int ret = parse_line_and_insert(line, root, &entries);
        if (ret < 0) {
            fclose(fcb);
            free_tree(root);
            log_error("decoder", "parse_codebook_error line=\"%s\"", line);
            return 1;
        }
    }
    fclose(fcb);

    log_info("decoder", "load_codebook entries=%d", entries);

    /* 開啟 encoded.bin 與輸出文字檔 */
    FILE *fenc = fopen(enc_fn, "rb");
    if (!fenc) {
        free_tree(root);
        log_error("decoder", "cannot_open_encoded file=%s", enc_fn);
        return 1;
    }
    FILE *fout = fopen(out_fn, "wb");
    if (!fout) {
        fclose(fenc);
        free_tree(root);
        log_error("decoder", "cannot_open_output file=%s", out_fn);
        return 1;
    }

    int status_ok = 1;
    unsigned long long num_decoded_symbols = 0;

    DNode *node     = root;
    int     seen_eof = 0;
    int     c;

    /* 逐 bit 走 Huffman tree，遇到葉節點就輸出，遇到 EOF 就停止 */
    while (!seen_eof && (c = fgetc(fenc)) != EOF) {
        unsigned char byte = (unsigned char)c;
        for (int bit = 7; bit >= 0; --bit) {
            int b = (byte >> bit) & 1;
            node  = (b == 0) ? node->zero : node->one;
            if (!node) {
                log_error("decoder",
                          "invalid_codeword bit_position_unknown reason=unexpected_prefix");
                status_ok = 0;
                seen_eof  = 1;
                break;
            }
            if (node->symbol != -1) {
                if (node->symbol == EOF_SYMBOL) {
                    seen_eof = 1;
                    break;
                } else {
                    fputc((unsigned char)node->symbol, fout);
                    num_decoded_symbols++;
                    node = root;
                }
            }
        }
    }

    fclose(fenc);
    fclose(fout);

    log_info("decoder",
             "decode_bitstream output_file=%s num_decoded_symbols=%llu",
             out_fn, (unsigned long long)num_decoded_symbols);

    log_info("metrics",
             "summary input_encoded=%s input_codebook=%s output_file=%s "
             "num_decoded_symbols=%llu status=%s",
             enc_fn,
             cb_fn,
             out_fn,
             (unsigned long long)num_decoded_symbols,
             status_ok ? "ok" : "error");

    log_info("decoder", "finish status=%s", status_ok ? "ok" : "error");

    free_tree(root);
    return status_ok ? 0 : 1;
}
