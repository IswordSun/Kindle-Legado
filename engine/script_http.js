// Install only for scripts that actually use response objects.
(function (java, request, getVariable, page, retry) {
    function fields(pairs, lower) {
        const key = name => lower ? String(name).toLowerCase() : String(name);
        const values = name => pairs.filter(([k]) => k === key(name)).map(([, v]) => v);
        const map = Object.create(null);
        for (const [name, value] of pairs) map[name] = value;
        Object.defineProperties(map, {
            get: {value: name => values(name).pop() ?? null},
            values: {value: values},
            size: {value: () => pairs.length},
            toString: {value: () => pairs.map(p => p.join(lower ? ': ' : '=')).join(lower ? '\n' : '; ')}
        });
        return map;
    }

    // Preserve string operations used by older rules, including JSON.parse.
    class Response extends String {
        constructor(reply) {
            super(reply.body);
            this.reply = reply;
        }
        url() { return this.reply.url; }
        raw() { return this; }
        request() { return this; }
        code() { return this.reply.code; }
        statusCode() { return this.code(); }
        message() { return this.reply.message; }
        statusMessage() { return this.message(); }
        callTime() { return this.reply.ms; }
        isSuccessful() { return this.code() >= 200 && this.code() < 300; }
        body() { return this.reply.body; }
        string() { return this.body(); }
        headers() { return this._headers ??= fields(this.reply.headers, true); }
        header(name) { return this.headers().get(name); }
        hasHeader(name) { return this.header(name) !== null; }
        contentType() { return this.header('content-type'); }
        cookies() { return this._cookies ??= fields(this.reply.cookies, false); }
        cookie(name) { return this.cookies().get(name); }
    }

    function send(method, url, body, headers, timeout) {
        return new Response(request(method, String(url), body, headers ?? null, Number(timeout) || null));
    }
    java.get = (url, headers, timeout) => /^https?:\/\//i.test(url)
        ? send('get', url, null, headers, timeout) : getVariable(url);
    java.head = (url, headers, timeout) => send('head', url, null, headers, timeout);
    java.post = (url, body, headers, timeout) => send('post', url, String(body ?? ''), headers, timeout);
    java.connect = (spec, headers, timeout) => send('connect', spec, null, headers, timeout);
    java.ajaxAll = specs => Array.isArray(specs) ? specs.map(spec => java.connect(spec)) : [];
    if (page) {
        globalThis.result = new Response(page);
        java.getStrResponse = (script, regex) => {
            if (script || regex) return java.webView();
            return new Response(retry());
        };
    }
})
