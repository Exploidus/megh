#include "megh.h"

#include <ctype.h>
#include <stdarg.h>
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
            default:   buf[w++] = p->src[i]; break;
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

/*
 * CLI Flag Parser
 */

bool megh_cli_parse(int argc, char **argv, MeghCliOpt *opts, size_t opt_count,
                    const char **out_err) {
    if (out_err) {
        *out_err = NULL;
    }
    if (!argv || (!opts && opt_count > 0)) {
        if (out_err) {
            *out_err = "invalid cli arguments";
        }
        return false;
    }
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strncmp(arg, "--", 2) == 0) {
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
        } else if (arg[0] == '-' && arg[1] != '\0') {
            char ch = arg[1];
            bool matched = false;
            for (size_t j = 0; j < opt_count; j++) {
                if (opts[j].short_name == ch) {
                    opts[j].present = true;
                    if (opts[j].takes_value) {
                        if (arg[2] != '\0') {
                            opts[j].value = arg + 2;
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
    }
    return true;
}

/*
 * Minimal HTTP/1.1 Parser & Router
 */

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
    size_t body_off = raw.len;
    MeghStr8 head = raw;
    if (hdr_end >= 0) {
        head = megh_str8_slice(raw, 0, (size_t)hdr_end);
        body_off = (size_t)hdr_end + 4;
    }
    out_req->body = megh_str8_slice(raw, body_off, raw.len);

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

    if (line_end >= 0) {
        size_t pos = (size_t)line_end + 2;
        while (pos < head.len) {
            MeghStr8 rem = megh_str8_slice(head, pos, head.len);
            ptrdiff_t next = megh_str8_find(rem, MEGH_STR("\r\n"));
            MeghStr8 line =
                next >= 0 ? megh_str8_slice(rem, 0, (size_t)next) : rem;
            ptrdiff_t colon = megh_str8_find(line, MEGH_STR(":"));
            if (colon > 0) {
                MeghStr8 k = megh_str8_trim(megh_str8_slice(line, 0, (size_t)colon));
                MeghStr8 v = megh_str8_trim(
                    megh_str8_slice(line, (size_t)colon + 1, line.len));
                const char *v_cstr = megh_str8_to_cstr(arena, v);
                megh_map_set(out_req->headers, k, (void *)v_cstr);
            }
            if (next < 0) {
                break;
            }
            pos += (size_t)next + 2;
        }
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
    size_t n = megh_vec_len(router->routes);
    for (size_t i = 0; i < n; i++) {
        if (megh_str8_eq(router->routes[i].method, req->method) &&
            megh_str8_eq(router->routes[i].path, req->path)) {
            MeghStr8 status = MEGH_STR("200 OK");
            MeghStr8 body = MEGH_STR("");
            router->routes[i].handler(req, arena, &status, &body,
                                      router->routes[i].user_data);
            const char *st_c = megh_str8_to_cstr(arena, status);
            const char *bd_c = megh_str8_to_cstr(arena, body);
            *out_response = megh_str8_fmt(
                arena,
                "HTTP/1.1 %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
                st_c ? st_c : "200 OK", body.len, bd_c ? bd_c : "");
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

static MeghLogLevel g_megh_log_level = MEGH_LOG_INFO;

void megh_log_set_level(MeghLogLevel level) {
    g_megh_log_level = level;
}

void megh_log(MeghLogLevel level, const char *file, int line, const char *fmt,
              ...) {
    if (level < g_megh_log_level || !fmt) {
        return;
    }
    const char *tag = "INFO";
    switch (level) {
    case MEGH_LOG_DEBUG: tag = "DEBUG"; break;
    case MEGH_LOG_INFO:  tag = "INFO";  break;
    case MEGH_LOG_WARN:  tag = "WARN";  break;
    case MEGH_LOG_ERROR: tag = "ERROR"; break;
    }
    fprintf(stderr, "[%s] %s:%d: ", tag, file ? file : "?", line);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}
