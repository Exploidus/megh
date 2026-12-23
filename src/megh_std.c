#include "megh.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Arena-Backed JSON Parser
 */

typedef struct MeghJsonParser {
    MeghArena *arena;
    const uint8_t *src;
    size_t len;
    size_t pos;
    int depth;
} MeghJsonParser;

static void json_skip_ws(MeghJsonParser *p) {
    while (p->pos < p->len) {
        uint8_t c = p->src[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            p->pos++;
        } else {
            break;
        }
    }
}

static bool json_parse_hex4(const uint8_t *p, uint32_t *out_cp) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        uint8_t c = p[i];
        uint32_t d = 0;
        if (c >= '0' && c <= '9') {
            d = (uint32_t)(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            d = (uint32_t)(10 + c - 'a');
        } else if (c >= 'A' && c <= 'F') {
            d = (uint32_t)(10 + c - 'A');
        } else {
            return false;
        }
        v = (v << 4) | d;
    }
    *out_cp = v;
    return true;
}

static size_t json_encode_utf8(uint32_t cp, uint8_t *dst) {
    if (cp <= 0x7F) {
        dst[0] = (uint8_t)cp;
        return 1;
    } else if (cp <= 0x7FF) {
        dst[0] = (uint8_t)(0xC0 | (cp >> 6));
        dst[1] = (uint8_t)(0x80 | (cp & 0x3F));
        return 2;
    } else if (cp <= 0xFFFF) {
        dst[0] = (uint8_t)(0xE0 | (cp >> 12));
        dst[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
        dst[2] = (uint8_t)(0x80 | (cp & 0x3F));
        return 3;
    }
    dst[0] = (uint8_t)(0xF0 | (cp >> 18));
    dst[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
    dst[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
    dst[3] = (uint8_t)(0x80 | (cp & 0x3F));
    return 4;
}

static bool json_parse_string(MeghJsonParser *p, MeghStr8 *out) {
    if (p->pos >= p->len || p->src[p->pos] != '"') {
        return false;
    }
    p->pos++;
    size_t start = p->pos;
    size_t cap = 0;
    while (p->pos < p->len && p->src[p->pos] != '"') {
        if (p->src[p->pos] == '\\') {
            p->pos++;
            if (p->pos >= p->len) {
                return false;
            }
        }
        p->pos++;
        cap++;
    }
    if (p->pos >= p->len || p->src[p->pos] != '"') {
        return false;
    }
    size_t raw_end = p->pos;
    p->pos++; /* consume closing quote */

    uint8_t *buf = (uint8_t *)megh_arena_alloc(p->arena, cap + 1);
    if (!buf) {
        return false;
    }
    size_t w = 0;
    for (size_t i = start; i < raw_end; i++) {
        uint8_t c = p->src[i];
        if (c == '\\' && i + 1 < raw_end) {
            i++;
            switch (p->src[i]) {
            case '"':  buf[w++] = '"';  break;
            case '\\': buf[w++] = '\\'; break;
            case '/':  buf[w++] = '/';  break;
            case 'b':  buf[w++] = '\b'; break;
            case 'f':  buf[w++] = '\f'; break;
            case 'n':  buf[w++] = '\n'; break;
            case 'r':  buf[w++] = '\r'; break;
            case 't':  buf[w++] = '\t'; break;
            case 'u': {
                if (i + 4 >= raw_end) {
                    return false;
                }
                uint32_t cp = 0;
                if (!json_parse_hex4(&p->src[i + 1], &cp)) {
                    return false;
                }
                i += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (i + 6 < raw_end && p->src[i + 1] == '\\' &&
                        p->src[i + 2] == 'u') {
                        uint32_t lo = 0;
                        if (!json_parse_hex4(&p->src[i + 3], &lo) ||
                            lo < 0xDC00 || lo > 0xDFFF) {
                            return false;
                        }
                        cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                        i += 6;
                    } else {
                        return false;
                    }
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    return false;
                }
                w += json_encode_utf8(cp, &buf[w]);
                break;
            }
            default:
                return false;
            }
        } else {
            buf[w++] = c;
        }
    }
    buf[w] = '\0';
    *out = (MeghStr8){buf, w};
    return true;
}

static MeghJsonVal *json_parse_value(MeghJsonParser *p);

static MeghJsonVal *json_parse_array(MeghJsonParser *p) {
    p->pos++; /* '[' */
    MeghJsonVal *v = megh_push_struct(p->arena, MeghJsonVal);
    if (!v) {
        return NULL;
    }
    v->type = MEGH_JSON_ARRAY;
    json_skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == ']') {
        p->pos++;
        return v;
    }
    while (p->pos < p->len) {
        MeghJsonVal *elem = json_parse_value(p);
        if (!elem) {
            return NULL;
        }
        megh_vec_push(p->arena, v->as.arr, elem);
        json_skip_ws(p);
        if (p->pos < p->len && p->src[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->pos < p->len && p->src[p->pos] == ']') {
            p->pos++;
            return v;
        }
        return NULL;
    }
    return NULL;
}

static MeghJsonVal *json_parse_object(MeghJsonParser *p) {
    p->pos++; /* '{' */
    MeghJsonVal *v = megh_push_struct(p->arena, MeghJsonVal);
    if (!v) {
        return NULL;
    }
    v->type = MEGH_JSON_OBJECT;
    json_skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == '}') {
        p->pos++;
        return v;
    }
    while (p->pos < p->len) {
        json_skip_ws(p);
        MeghStr8 key;
        if (!json_parse_string(p, &key)) {
            return NULL;
        }
        json_skip_ws(p);
        if (p->pos >= p->len || p->src[p->pos] != ':') {
            return NULL;
        }
        p->pos++;
        MeghJsonVal *val = json_parse_value(p);
        if (!val) {
            return NULL;
        }
        MeghJsonKV kv = {key, val};
        megh_vec_push(p->arena, v->as.obj, kv);
        json_skip_ws(p);
        if (p->pos < p->len && p->src[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->pos < p->len && p->src[p->pos] == '}') {
            p->pos++;
            return v;
        }
        return NULL;
    }
    return NULL;
}

static MeghJsonVal *json_parse_value(MeghJsonParser *p) {
    if (p->depth > 128) {
        return NULL;
    }
    p->depth++;
    json_skip_ws(p);
    if (p->pos >= p->len) {
        p->depth--;
        return NULL;
    }

    uint8_t c = p->src[p->pos];
    MeghJsonVal *res = NULL;

    if (c == '{') {
        res = json_parse_object(p);
    } else if (c == '[') {
        res = json_parse_array(p);
    } else if (c == '"') {
        MeghStr8 s;
        if (json_parse_string(p, &s)) {
            res = megh_push_struct(p->arena, MeghJsonVal);
            if (res) {
                res->type = MEGH_JSON_STRING;
                res->as.str = s;
            }
        }
    } else if (p->len - p->pos >= 4 && memcmp(p->src + p->pos, "true", 4) == 0) {
        p->pos += 4;
        res = megh_push_struct(p->arena, MeghJsonVal);
        if (res) {
            res->type = MEGH_JSON_BOOL;
            res->as.boolean = true;
        }
    } else if (p->len - p->pos >= 5 && memcmp(p->src + p->pos, "false", 5) == 0) {
        p->pos += 5;
        res = megh_push_struct(p->arena, MeghJsonVal);
        if (res) {
            res->type = MEGH_JSON_BOOL;
            res->as.boolean = false;
        }
    } else if (p->len - p->pos >= 4 && memcmp(p->src + p->pos, "null", 4) == 0) {
        p->pos += 4;
        res = megh_push_struct(p->arena, MeghJsonVal);
        if (res) {
            res->type = MEGH_JSON_NULL;
        }
    } else if (c == '-' || isdigit(c)) {
        size_t start = p->pos;
        if (p->src[p->pos] == '-') {
            p->pos++;
        }
        while (p->pos < p->len) {
            uint8_t ch = p->src[p->pos];
            if (isdigit(ch) || ch == '.' || ch == 'e' || ch == 'E' ||
                ch == '+' || ch == '-') {
                p->pos++;
            } else {
                break;
            }
        }
        size_t nlen = p->pos - start;
        char *tmp = (char *)megh_arena_alloc(p->arena, nlen + 1);
        if (tmp && nlen > 0) {
            memcpy(tmp, p->src + start, nlen);
            tmp[nlen] = '\0';
            char *endp = NULL;
            double num = strtod(tmp, &endp);
            if (endp == tmp + nlen) {
                res = megh_push_struct(p->arena, MeghJsonVal);
                if (res) {
                    res->type = MEGH_JSON_NUMBER;
                    res->as.number = num;
                }
            }
        }
    }

    p->depth--;
    return res;
}

MeghJsonVal *megh_json_parse(MeghArena *arena, MeghStr8 input, bool *out_ok) {
    if (out_ok) {
        *out_ok = false;
    }
    if (!arena || !input.data) {
        return NULL;
    }
    MeghJsonParser p = {arena, input.data, input.len, 0, 0};
    MeghJsonVal *v = json_parse_value(&p);
    if (!v) {
        return NULL;
    }
    json_skip_ws(&p);
    if (p.pos != p.len) {
        return NULL;
    }
    if (out_ok) {
        *out_ok = true;
    }
    return v;
}

const MeghJsonVal *megh_json_get(const MeghJsonVal *obj, const char *key) {
    if (!obj || obj->type != MEGH_JSON_OBJECT || !key) {
        return NULL;
    }
    MeghStr8 k = megh_str8_from_cstr(key);
    size_t n = megh_vec_len(obj->as.obj);
    for (size_t i = 0; i < n; i++) {
        if (megh_str8_eq(obj->as.obj[i].key, k)) {
            return obj->as.obj[i].val;
        }
    }
    return NULL;
}

static void json_buf_push_str(MeghArena *arena, MeghVec(char) *buf,
                              const char *s, size_t len) {
    for (size_t i = 0; i < len; i++) {
        megh_vec_push(arena, *buf, s[i]);
    }
}

static void json_buf_push_escaped(MeghArena *arena, MeghVec(char) *buf,
                                  MeghStr8 s) {
    megh_vec_push(arena, *buf, '"');
    for (size_t i = 0; i < s.len; i++) {
        uint8_t c = s.data[i];
        switch (c) {
        case '"':  json_buf_push_str(arena, buf, "\\\"", 2); break;
        case '\\': json_buf_push_str(arena, buf, "\\\\", 2); break;
        case '\b': json_buf_push_str(arena, buf, "\\b", 2); break;
        case '\f': json_buf_push_str(arena, buf, "\\f", 2); break;
        case '\n': json_buf_push_str(arena, buf, "\\n", 2); break;
        case '\r': json_buf_push_str(arena, buf, "\\r", 2); break;
        case '\t': json_buf_push_str(arena, buf, "\\t", 2); break;
        default:
            if (c < 0x20) {
                char esc[7];
                int n = snprintf(esc, sizeof(esc), "\\u%04x", (unsigned)c);
                if (n > 0) {
                    json_buf_push_str(arena, buf, esc, (size_t)n);
                }
            } else {
                megh_vec_push(arena, *buf, (char)c);
            }
            break;
        }
    }
    megh_vec_push(arena, *buf, '"');
}

static void json_write_val(MeghArena *arena, MeghVec(char) *buf,
                           const MeghJsonVal *v, int depth) {
    if (!v || depth > 128) {
        json_buf_push_str(arena, buf, "null", 4);
        return;
    }
    switch (v->type) {
    case MEGH_JSON_NULL:
        json_buf_push_str(arena, buf, "null", 4);
        break;
    case MEGH_JSON_BOOL:
        if (v->as.boolean) {
            json_buf_push_str(arena, buf, "true", 4);
        } else {
            json_buf_push_str(arena, buf, "false", 5);
        }
        break;
    case MEGH_JSON_NUMBER: {
        char num[64];
        int n = snprintf(num, sizeof(num), "%.17g", v->as.number);
        if (n > 0) {
            json_buf_push_str(arena, buf, num, (size_t)n);
        }
        break;
    }
    case MEGH_JSON_STRING:
        json_buf_push_escaped(arena, buf, v->as.str);
        break;
    case MEGH_JSON_ARRAY: {
        megh_vec_push(arena, *buf, '[');
        size_t n = megh_vec_len(v->as.arr);
        for (size_t i = 0; i < n; i++) {
            if (i > 0) {
                megh_vec_push(arena, *buf, ',');
            }
            json_write_val(arena, buf, v->as.arr[i], depth + 1);
        }
        megh_vec_push(arena, *buf, ']');
        break;
    }
    case MEGH_JSON_OBJECT: {
        megh_vec_push(arena, *buf, '{');
        size_t n = megh_vec_len(v->as.obj);
        for (size_t i = 0; i < n; i++) {
            if (i > 0) {
                megh_vec_push(arena, *buf, ',');
            }
            json_buf_push_escaped(arena, buf, v->as.obj[i].key);
            megh_vec_push(arena, *buf, ':');
            json_write_val(arena, buf, v->as.obj[i].val, depth + 1);
        }
        megh_vec_push(arena, *buf, '}');
        break;
    }
    }
}

MeghStr8 megh_json_stringify(MeghArena *arena, const MeghJsonVal *val) {
    if (!arena || !val) {
        return (MeghStr8){NULL, 0};
    }
    MeghVec(char) buf = NULL;
    json_write_val(arena, &buf, val, 0);
    size_t len = megh_vec_len(buf);
    megh_vec_push(arena, buf, '\0');
    return (MeghStr8){(const uint8_t *)buf, len};
}

/*
 * CLI Flag Parser
 */

bool megh_cli_parse_pos(int argc, char **argv, MeghCliOpt *opts, size_t opt_count,
                        const char **pos_out, size_t pos_cap, size_t *pos_count,
                        const char **out_err) {
    if (out_err) {
        *out_err = NULL;
    }
    if (pos_count) {
        *pos_count = 0;
    }
    if (!argv || (!opts && opt_count > 0)) {
        if (out_err) {
            *out_err = "invalid cli arguments";
        }
        return false;
    }
    bool after_dashdash = false;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!after_dashdash && strcmp(arg, "--") == 0) {
            after_dashdash = true;
            continue;
        }
        if (!after_dashdash && strncmp(arg, "--", 2) == 0) {
            const char *name = arg + 2;
            const char *eq = strchr(name, '=');
            size_t nlen = eq ? (size_t)(eq - name) : strlen(name);
            bool matched = false;
            for (size_t j = 0; j < opt_count; j++) {
                if (opts[j].long_name &&
                    strlen(opts[j].long_name) == nlen &&
                    strncmp(opts[j].long_name, name, nlen) == 0) {
                    opts[j].present = true;
                    if (opts[j].takes_value) {
                        if (eq) {
                            opts[j].value = eq + 1;
                        } else if (i + 1 < argc) {
                            opts[j].value = argv[++i];
                        } else {
                            if (out_err) {
                                *out_err = "missing option value";
                            }
                            return false;
                        }
                    }
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                if (out_err) {
                    *out_err = arg;
                }
                return false;
            }
        } else if (!after_dashdash && arg[0] == '-' && arg[1] != '\0') {
            for (size_t k = 1; arg[k] != '\0'; k++) {
                char ch = arg[k];
                bool matched = false;
                for (size_t j = 0; j < opt_count; j++) {
                    if (opts[j].short_name == ch) {
                        opts[j].present = true;
                        if (opts[j].takes_value) {
                            if (arg[k + 1] != '\0') {
                                opts[j].value = arg + k + 1;
                                k = strlen(arg) - 1; /* consumed rest of arg */
                            } else if (i + 1 < argc) {
                                opts[j].value = argv[++i];
                            } else {
                                if (out_err) {
                                    *out_err = "missing option value";
                                }
                                return false;
                            }
                        }
                        matched = true;
                        break;
                    }
                }
                if (!matched) {
                    if (out_err) {
                        *out_err = arg;
                    }
                    return false;
                }
            }
        } else {
            if (pos_out && pos_count && *pos_count < pos_cap) {
                pos_out[*pos_count] = arg;
            }
            if (pos_count) {
                (*pos_count)++;
            }
        }
    }
    return true;
}

bool megh_cli_parse(int argc, char **argv, MeghCliOpt *opts, size_t opt_count,
                    const char **out_err) {
    return megh_cli_parse_pos(argc, argv, opts, opt_count, NULL, 0, NULL,
                              out_err);
}

/*
 * Minimal HTTP/1.1 Parser & Router
 */

static MeghStr8 http_lower_ascii(MeghArena *arena, MeghStr8 s) {
    uint8_t *buf = (uint8_t *)megh_arena_alloc(arena, s.len + 1);
    if (!buf) {
        return (MeghStr8){NULL, 0};
    }
    for (size_t i = 0; i < s.len; i++) {
        uint8_t c = s.data[i];
        buf[i] = (c >= 'A' && c <= 'Z') ? (uint8_t)(c + ('a' - 'A')) : c;
    }
    buf[s.len] = '\0';
    return (MeghStr8){buf, s.len};
}

static bool http_parse_u64_strict(const char *s, size_t *out_val) {
    if (!s || *s == '\0') {
        return false;
    }
    size_t val = 0;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        size_t d = (size_t)(*p - '0');
        if (val > (SIZE_MAX - d) / 10) {
            return false;
        }
        val = val * 10 + d;
    }
    *out_val = val;
    return true;
}

static bool http_decode_chunked(MeghArena *arena, MeghStr8 raw_body,
                                MeghStr8 *out_decoded) {
    MeghVec(uint8_t) out = NULL;
    size_t pos = 0;
    for (;;) {
        if (pos >= raw_body.len) {
            return false;
        }
        MeghStr8 rem = megh_str8_slice(raw_body, pos, raw_body.len);
        ptrdiff_t crlf = megh_str8_find(rem, MEGH_STR("\r\n"));
        if (crlf <= 0) {
            return false;
        }
        MeghStr8 sz_line = megh_str8_slice(rem, 0, (size_t)crlf);
        ptrdiff_t semi = megh_str8_find(sz_line, MEGH_STR(";"));
        if (semi >= 0) {
            sz_line = megh_str8_slice(sz_line, 0, (size_t)semi);
        }
        sz_line = megh_str8_trim(sz_line);
        if (sz_line.len == 0) {
            return false;
        }
        size_t chunk_sz = 0;
        for (size_t i = 0; i < sz_line.len; i++) {
            uint8_t c = sz_line.data[i];
            size_t hex = 0;
            if (c >= '0' && c <= '9') {
                hex = (size_t)(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                hex = (size_t)(10 + c - 'a');
            } else if (c >= 'A' && c <= 'F') {
                hex = (size_t)(10 + c - 'A');
            } else {
                return false;
            }
            if (chunk_sz > (SIZE_MAX - hex) / 16) {
                return false;
            }
            chunk_sz = chunk_sz * 16 + hex;
        }
        pos += (size_t)crlf + 2;
        if (chunk_sz == 0) {
            /* Consume optional trailer lines until an empty CRLF line. */
            for (;;) {
                if (pos + 2 > raw_body.len) {
                    return false;
                }
                if (raw_body.data[pos] == '\r' && raw_body.data[pos + 1] == '\n') {
                    break;
                }
                MeghStr8 trem = megh_str8_slice(raw_body, pos, raw_body.len);
                ptrdiff_t tcrlf = megh_str8_find(trem, MEGH_STR("\r\n"));
                if (tcrlf <= 0) {
                    return false;
                }
                pos += (size_t)tcrlf + 2;
            }
            size_t len = megh_vec_len(out);
            megh_vec_push(arena, out, 0);
            *out_decoded = (MeghStr8){out, len};
            return true;
        }
        if (chunk_sz > raw_body.len - pos || pos + chunk_sz + 2 > raw_body.len) {
            return false;
        }
        for (size_t i = 0; i < chunk_sz; i++) {
            megh_vec_push(arena, out, raw_body.data[pos + i]);
        }
        pos += chunk_sz;
        if (raw_body.data[pos] != '\r' || raw_body.data[pos + 1] != '\n') {
            return false;
        }
        pos += 2;
    }
}

static bool http_has_ctl(MeghStr8 s) {
    for (size_t i = 0; i < s.len; i++) {
        uint8_t c = s.data[i];
        if (c < 0x20 || c == 0x7f) {
            return true;
        }
    }
    return false;
}

bool megh_http_parse_request(MeghArena *arena, MeghStr8 raw,
                             MeghHttpReq *out_req) {
    if (!arena || !out_req || !raw.data || raw.len == 0) {
        return false;
    }
    memset(out_req, 0, sizeof(*out_req));
    out_req->headers = megh_map_create(arena, 16);
    if (!out_req->headers) {
        return false;
    }

    ptrdiff_t hdr_end = megh_str8_find(raw, MEGH_STR("\r\n\r\n"));
    if (hdr_end < 0) {
        return false;
    }
    MeghStr8 head = megh_str8_slice(raw, 0, (size_t)hdr_end);
    MeghStr8 raw_body = megh_str8_slice(raw, (size_t)hdr_end + 4, raw.len);

    ptrdiff_t line_end = megh_str8_find(head, MEGH_STR("\r\n"));
    MeghStr8 req_line =
        line_end >= 0 ? megh_str8_slice(head, 0, (size_t)line_end) : head;

    ptrdiff_t sp1 = megh_str8_find(req_line, MEGH_STR(" "));
    if (sp1 <= 0) {
        return false;
    }
    out_req->method = megh_str8_slice(req_line, 0, (size_t)sp1);
    MeghStr8 rest = megh_str8_slice(req_line, (size_t)sp1 + 1, req_line.len);
    ptrdiff_t sp2 = megh_str8_find(rest, MEGH_STR(" "));
    if (sp2 <= 0) {
        return false;
    }
    out_req->path = megh_str8_slice(rest, 0, (size_t)sp2);
    out_req->version = megh_str8_slice(rest, (size_t)sp2 + 1, rest.len);

    if (http_has_ctl(out_req->method) || http_has_ctl(out_req->path) ||
        (!megh_str8_eq(out_req->version, MEGH_STR("HTTP/1.1")) &&
         !megh_str8_eq(out_req->version, MEGH_STR("HTTP/1.0")))) {
        return false;
    }

    bool has_cl_header = false;
    if (line_end >= 0) {
        size_t pos = (size_t)line_end + 2;
        while (pos < head.len) {
            MeghStr8 rem = megh_str8_slice(head, pos, head.len);
            ptrdiff_t next = megh_str8_find(rem, MEGH_STR("\r\n"));
            MeghStr8 line =
                next >= 0 ? megh_str8_slice(rem, 0, (size_t)next) : rem;
            ptrdiff_t colon = megh_str8_find(line, MEGH_STR(":"));
            if (colon <= 0) {
                return false;
            }
            MeghStr8 k_raw = megh_str8_slice(line, 0, (size_t)colon);
            for (size_t i = 0; i < k_raw.len; i++) {
                uint8_t c = k_raw.data[i];
                if (c <= 0x20 || c == 0x7f) {
                    return false;
                }
            }
            MeghStr8 k = k_raw;
            MeghStr8 v = megh_str8_trim(
                megh_str8_slice(line, (size_t)colon + 1, line.len));
            if (k.len == 0 || http_has_ctl(v)) {
                return false;
            }
            MeghStr8 k_low = http_lower_ascii(arena, k);
            if (megh_str8_eq(k_low, MEGH_STR("content-length"))) {
                if (has_cl_header) {
                    return false;
                }
                has_cl_header = true;
            }
            const char *v_cstr = megh_str8_to_cstr(arena, v);
            megh_map_set(out_req->headers, k_low, (void *)v_cstr);
            if (next < 0) {
                break;
            }
            pos += (size_t)next + 2;
        }
    }

    bool found_te = false;
    const char *te = (const char *)megh_map_get(
        out_req->headers, MEGH_STR("transfer-encoding"), &found_te);
    bool found_cl = false;
    const char *cl = (const char *)megh_map_get(
        out_req->headers, MEGH_STR("content-length"), &found_cl);

    if (found_te && found_cl) {
        return false;
    }

    if (found_te && te) {
        MeghStr8 te_low = http_lower_ascii(arena, megh_str8_from_cstr(te));
        if (megh_str8_find(te_low, MEGH_STR("chunked")) >= 0) {
            return http_decode_chunked(arena, raw_body, &out_req->body);
        }
    }
    if (found_cl && cl) {
        size_t cl_val = 0;
        if (!http_parse_u64_strict(cl, &cl_val) || raw_body.len < cl_val) {
            return false;
        }
        out_req->body = megh_str8_slice(raw_body, 0, cl_val);
    } else {
        out_req->body = raw_body;
    }
    return true;
}

typedef struct MeghRouteEntry {
    MeghStr8 method;
    MeghStr8 path;
    MeghHttpHandler handler;
    void *user_data;
} MeghRouteEntry;

struct MeghHttpRouter {
    MeghArena *arena;
    MeghVec(MeghRouteEntry) routes;
};

MeghHttpRouter *megh_http_router_create(MeghArena *arena) {
    if (!arena) {
        return NULL;
    }
    MeghHttpRouter *r = megh_push_struct(arena, MeghHttpRouter);
    if (r) {
        r->arena = arena;
    }
    return r;
}

void megh_http_route(MeghHttpRouter *router, const char *method,
                     const char *path, MeghHttpHandler handler,
                     void *user_data) {
    if (!router || !method || !path || !handler) {
        return;
    }
    MeghRouteEntry e;
    e.method = megh_str8_dup(router->arena, megh_str8_from_cstr(method));
    e.path = megh_str8_dup(router->arena, megh_str8_from_cstr(path));
    e.handler = handler;
    e.user_data = user_data;
    megh_vec_push(router->arena, router->routes, e);
}

bool megh_http_dispatch(const MeghHttpRouter *router, const MeghHttpReq *req,
                        MeghArena *arena, MeghStr8 *out_response) {
    if (!router || !req || !arena || !out_response) {
        return false;
    }
    MeghStr8 route_path = req->path;
    ptrdiff_t qmark = megh_str8_find(route_path, MEGH_STR("?"));
    if (qmark >= 0) {
        route_path = megh_str8_slice(route_path, 0, (size_t)qmark);
    }
    size_t n = megh_vec_len(router->routes);
    for (size_t i = 0; i < n; i++) {
        if (megh_str8_eq(router->routes[i].method, req->method) &&
            megh_str8_eq(router->routes[i].path, route_path)) {
            MeghStr8 status = MEGH_STR("200 OK");
            MeghStr8 body = MEGH_STR("");
            router->routes[i].handler(req, arena, &status, &body,
                                      router->routes[i].user_data);
            const char *st_c = megh_str8_to_cstr(arena, status);
            MeghStr8 hdr = megh_str8_fmt(
                arena,
                "HTTP/1.1 %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                st_c ? st_c : "200 OK", body.len);
            size_t total = hdr.len + body.len;
            uint8_t *buf = (uint8_t *)megh_arena_alloc(arena, total + 1);
            if (!buf) {
                return false;
            }
            if (hdr.len > 0) {
                memcpy(buf, hdr.data, hdr.len);
            }
            if (body.len > 0 && body.data) {
                memcpy(buf + hdr.len, body.data, body.len);
            }
            buf[total] = '\0';
            *out_response = (MeghStr8){buf, total};
            return true;
        }
    }
    *out_response = MEGH_STR(
        "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\nConnection: close\r\n\r\nNot Found");
    return false;
}

/*
 * Structured Logger
 */

static atomic_int g_megh_log_level = MEGH_LOG_INFO;

void megh_log_set_level(MeghLogLevel level) {
    atomic_store_explicit(&g_megh_log_level, (int)level, memory_order_relaxed);
}

void megh_log(MeghLogLevel level, const char *file, int line, const char *fmt,
              ...) {
    if ((int)level < atomic_load_explicit(&g_megh_log_level, memory_order_relaxed) ||
        !fmt) {
        return;
    }
    const char *tag = "INFO";
    switch (level) {
    case MEGH_LOG_DEBUG: tag = "DEBUG"; break;
    case MEGH_LOG_INFO:  tag = "INFO";  break;
    case MEGH_LOG_WARN:  tag = "WARN";  break;
    case MEGH_LOG_ERROR: tag = "ERROR"; break;
    }
    char line_buf[1024];
    int n1 = snprintf(line_buf, sizeof(line_buf), "[%s] %s:%d: ", tag,
                      file ? file : "?", line);
    if (n1 < 0) {
        return;
    }
    size_t pos = (size_t)n1 < sizeof(line_buf) ? (size_t)n1 : sizeof(line_buf) - 1;
    va_list ap;
    va_start(ap, fmt);
    int n2 = vsnprintf(line_buf + pos, sizeof(line_buf) - pos, fmt, ap);
    va_end(ap);
    if (n2 > 0) {
        pos += (size_t)n2;
        if (pos >= sizeof(line_buf)) {
            pos = sizeof(line_buf) - 1;
        }
    }
    if (pos + 1 < sizeof(line_buf)) {
        line_buf[pos++] = '\n';
    } else {
        line_buf[sizeof(line_buf) - 1] = '\n';
        pos = sizeof(line_buf);
    }
    fwrite(line_buf, 1, pos, stderr);
}
