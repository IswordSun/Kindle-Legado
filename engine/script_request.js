// Install only in contexts that use a request helper.
(function (java, parse, digest) {
    // JsURL exposes a Java map. Keep raw keys, decode values once, and let
    // the last assignment win. Keep keys such as "__proto__" out of objects.
    class Params extends Map {
        get(key) { return super.has(key) ? super.get(key) : null; }
        containsKey(key) { return this.has(key); }
    }
    java.toURL = (address, base) => {
        const {origin, host, pathname, query} = parse(String(address), base == null ? '' : String(base));
        const searchParams = query == null ? null : new Params();
        if (query) {
            for (const pair of query.split('&')) {
                const i = pair.indexOf('=');
                if (i < 0) continue;
                searchParams.set(pair.slice(0, i), decodeURIComponent(pair.slice(i + 1).replace(/\+/g, ' ')));
            }
        }
        return {origin, host, pathname, searchParams,
            getOrigin: () => origin, getHost: () => host, getPathname: () => pathname,
            getSearchParams: () => searchParams};
    };
    java.digestHex = (text, name) => digest(text, name, null, false);
    java.digestBase64Str = (text, name) => digest(text, name, null, true);
    function hmac(text, name, key, base64) {
        if (key == null) throw new TypeError('missing HMAC key');
        return digest(text, name, key, base64);
    }
    java.HMacHex = (text, name, key) => hmac(text, name, key, false);
    java.HMacBase64 = (text, name, key) => hmac(text, name, key, true);
})
