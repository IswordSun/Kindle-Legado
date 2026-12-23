// Loaded on the first byte conversion or AES operation in a source rule.
(function (java, decode, encode, crypt, randomKey) {
    function charset(name) {
        if (!name || typeof name === 'number') return 'utf-8';
        const value = String(name).toLowerCase().replace(/_/g, '-');
        if (value === 'utf8') return 'utf-8';
        if (/^(iso-?8859-1|latin1)$/.test(value)) return 'iso-8859-1';
        return value;
    }

    // Java byte[] is signed. Preserve the legacy text conversion and the
    // binary request-body hook used by the OkHttp compatibility layer.
    class Bytes extends Int8Array {
        get __legadoByteArrayBase64() { return encode(this, 'base64'); }
        toString() { return encode(this, 'utf-8'); }
        toJSON() { return this.toString(); }
    }

    function bytes(data, format = 'utf-8') {
        if (typeof data === 'string' || data instanceof String)
            return new Bytes(decode(String(data), format));
        if (data instanceof Int8Array) return data;
        if (data instanceof ArrayBuffer || data instanceof Uint8Array || Array.isArray(data))
            return new Bytes(data);
        throw new TypeError('expected text or byte array');
    }

    java.strToBytes = (s, name) => bytes(s, charset(name));
    java.bytesToStr = (b, name) => encode(bytes(b), charset(name));
    java.hexDecodeToByteArray = s => bytes(s, 'hex');
    java.hexEncodeToString = s => encode(bytes(s), 'hex');
    java.base64DecodeToByteArray = s => bytes(s, 'base64');
    java.base64Encode = (data, flags = 2) => {
        const text = encode(bytes(data), flags & 8 ? 'base64url' : 'base64');
        return flags & 1 ? text.replace(/=+$/, '') : text;
    };
    // These older text helpers return empty strings on malformed input.
    java.hexDecodeToString = s => {
        try { return String(bytes(s, 'hex')); } catch (_) { return ''; }
    };
    java.base64Decode = (s, name) => {
        try { return encode(bytes(s, 'base64'), charset(name)); } catch (_) { return ''; }
    };

    java.createSymmetricCrypto = function (transformation, key, iv) {
        const spec = String(transformation).trim().toLowerCase();
        const match = /^aes(?:\/(cbc|ecb)\/(pkcs5padding|pkcs7padding|zeropadding|nopadding))?$/.exec(spec);
        if (!match) throw new TypeError('unsupported cipher');
        const secret = key == null ? new Bytes(randomKey()) : bytes(key).slice();
        const vector = match[1] === 'cbc' ? bytes(iv).slice() : null;
        if (![16, 24, 32].includes(secret.length) || (vector && vector.length !== 16))
            throw new TypeError('invalid AES key or IV length');
        const run = (data, decrypt) =>
            new Bytes(crypt(secret, vector, data, match[2] || 'pkcs5padding', decrypt));
        const encrypt = (plain, name) => run(bytes(plain, charset(name)), false);
        function decrypt(data) {
            if (typeof data === 'string' || data instanceof String) {
                const text = String(data).trim();
                data = bytes(text, /^(?:[a-f0-9]{2})+$/i.test(text) ? 'hex' : 'base64');
            }
            return run(bytes(data), true);
        }
        return {
            encrypt, decrypt,
            encryptBase64: (data, name) => encode(encrypt(data, name), 'base64'),
            encryptHex: (data, name) => encode(encrypt(data, name), 'hex'),
            decryptStr: (data, name) => encode(decrypt(data), charset(name))
        };
    };

    const legacy = operation => (data, key, spec, iv) => {
        const aes = java.createSymmetricCrypto(spec, key, iv);
        return aes[operation](data);
    };
    java.aesEncodeToByteArray = legacy('encrypt');
    java.aesEncodeToBase64String = legacy('encryptBase64');
    java.aesDecodeToByteArray = java.aesBase64DecodeToByteArray = legacy('decrypt');
    java.aesDecodeToString = legacy('decryptStr');
    java.aesBase64DecodeToString = (...args) => {
        try { return java.aesDecodeToString(...args); } catch (_) { return ''; }
    };
})
