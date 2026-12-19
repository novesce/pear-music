// SPDX-License-Identifier: GPL-3.0-only
// In-memory module linking for Cider bundles. No path in the archive is
// interpreted as a filesystem lookup, origin or URL.
static const char *asset_type(const char *key) {
    static const char *const types[][2] = {{".png", "image/png"},         {".jpg", "image/jpeg"},
                                           {".jpeg", "image/jpeg"},       {".webp", "image/webp"},
                                           {".svg", "image/svg+xml"},     {".css", "text/css"},
                                           {".json", "application/json"}, {".woff2", "font/woff2"}};
    if (script(key)) return "text/javascript";
    for (size_t i = 0; i < LEN(types); ++i)
        if (suffix(key, types[i][0])) return types[i][1];
    return NULL;
}
static int resolve(const char *key, struct token t, const struct entry *files, unsigned count,
                   size_t prefix) {
    if (!quoted(t) || t.len > 514 || t.len < 3 || (t.p[1] != '.' && t.p[1] != '/')) return -1;
    char rel[513], path[513];
    memcpy(rel, t.p + 1, t.len - 2);
    rel[t.len - 2] = 0;
    COPY(path, key);
    char *base = strrchr(path, '/');
    if (!base || *rel == '/')
        *path = 0;
    else
        base[1] = 0;
    char *s = rel + (*rel == '/');
    while (*s == '.') {
        if (!strncmp(s, "./", 2))
            s += 2;
        else if (!strncmp(s, "../", 3) && *path) {
            path[strlen(path) - 1] = 0;
            char *last = strrchr(path, '/');
            if (last)
                last[1] = 0;
            else
                *path = 0;
            s += 3;
        } else
            return -1;
    }
    if (strlen(path) + strlen(s) > 512 || !script(s)) return -1;
    strcat(path, s);
    for (unsigned i = 0; i < count; i++)
        if (!strcmp(files[i].name + prefix, path)) return (int)i;
    return -1;
}
static bool asset(struct cider_slot *p, const char *key, const char *data, size_t size, const char *mime,
                  const struct entry *files, unsigned count, size_t prefix) {
    struct area linked = {0};
    if (script(key)) {
        if (memchr(data, 0, size)) return false;
        json_t *valid = json_stringn(data, size);
        if (!valid) return false;
        json_decref(valid);
    }
    // Give ESM imports including dynamic import('./chunk.js') an import-map
    // key. A cycle never causes recursive expansion.
    if (count > 1 && script(key)) {
        struct lexer l = {.p = data};
        advance(&l);
        const char *start = data;
        size_t used = 0;
        unsigned seen = 0;
        while (l.cur.len) {
            if (!accept(&l, "from") && !accept(&l, "import")) {
                advance(&l);
                continue;
            }
            accept(&l, "(");
            if (!quoted(l.cur)) continue;
            if (++seen > 4096) {
                area_free(&linked);
                return false;
            }
            int match = resolve(key, l.cur, files, count, prefix);
            if (match < 0) continue;
            if (!linked.base) linked = area_new(size + 4096 * 32 + 1, true);
            if (!linked.base) return false;
            char alias[32];
            snprintf(alias, sizeof alias, "@pear/bundle/%d", match);
            if (json_object_set_new(p->modules, alias, json_string(files[match].name + prefix))) {
                area_free(&linked);
                return false;
            }
            char *out = linked.base;
            size_t n = l.cur.p - start;
            memcpy(out + used, start, n);
            used += n;
            used += snprintf(out + used, 32, "'%s'", alias);
            start = l.cur.p + l.cur.len;
            advance(&l);
        }
        if (linked.base) {
            size_t left = size - (size_t)(start - data);
            memcpy((char *)linked.base + used, start, left);
            size = used + left;
            data = linked.base;
        }
    }
    size_t cap = 64 + 4 * ((size + 2) / 3);
    struct area b64 = area_new(cap, true);
    if (!b64.base) {
        area_free(&linked);
        return false;
    }
    char *uri = b64.base;
    size_t n = snprintf(uri, 64, "data:%s;base64,", mime);
    int written = EVP_EncodeBlock((unsigned char *)uri + n, (const unsigned char *)data, (int)size);
    bool ok =
        written > 0 && !json_object_set_new(p->files, key, json_stringn_nocheck(uri, n + written));
    area_free(&b64);
    area_free(&linked);
    return ok;
}
static bool standalone(struct cider_slot *p, const char *data, size_t n) {
    bool ok = translate(&p->pack, data, n);
    if (n > MAX_JS || memchr(data, 0, n)) return false;
    struct lexer l = {.p = data};
    advance(&l);
    while (l.cur.len) {
        if (!key(&l, "identifier")) {
            advance(&l);
            continue;
        }
        if (!accept(&l, ":") || !quoted(l.cur) || l.cur.len < 3 || l.cur.len > 130) continue;
        memcpy(p->view.id, l.cur.p + 1, l.cur.len - 2);
        p->view.id[l.cur.len - 2] = 0;
        if (strspn(p->view.id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") !=
            strlen(p->view.id))
            continue;
        COPY(p->view.name, p->view.id);
        COPY(p->main, "plugin.js");
        p->files = json_object();
        p->modules = json_object();
        return p->files && p->modules && asset(p, p->main, data, n, "text/javascript", NULL, 0, 0);
    }
    return ok;
}
