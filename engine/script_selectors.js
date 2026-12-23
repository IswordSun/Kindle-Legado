// The rule's original document survives intermediate CSS/JSON selections.
// Each QuickJS context owns its own document, including setContent changes.
(openDocument => function (java, document, base, query) {
    function list(items) {
        return Object.defineProperties(items, {
            size: {value() { return this.length; }},
            isEmpty: {value() { return !this.length; }},
            get: {value(i) { return this[i]; }},
            first: {value() { return this[0] ?? null; }},
            last: {value() { return this[this.length - 1] ?? null; }},
            toArray: {value() { return this.slice(); }}
        });
    }

    let detached;
    class Element {
        constructor(tag) {
            if (new.target !== Element) return;
            // A generated TOC can contain thousands of independent links.
            // Share one arena per evaluation, never a document per link.
            if (!detached) detached = parse('');
            return detached.createElement(tag);
        }
        toString() { return this.outerHtml(); }
        toJSON() { return this.outerHtml(); }
        selectFirst(css) { return this.select(css).first(); }
    }

    // Only list rules consume nodes as HTML rows. JSON.stringify on a plain
    // array of nodes would otherwise turn each row into a JSON string.
    const saveRows = Symbol('saveRows');
    Object.defineProperty(java, '__listMarkup', {value(result) {
        const rows = result instanceof Element ? [result] : result;
        if (!Array.isArray(rows) || !rows.length) return null;
        for (const item of rows) if (!(item instanceof Element)) return null;
        return rows[0][saveRows]?.(rows) ?? rows.map(node => node.outerHtml()).join('');
    }});

    class Snapshot extends Element {
        constructor(row) { super(); this.row = row; }
        tagName() { return this.row[0]; }
        hasAttr(key) { return Object.prototype.hasOwnProperty.call(this.row[1], String(key).toLowerCase()); }
        attr(key) { return this.hasAttr(key) ? this.row[1][String(key).toLowerCase()] : ''; }
        text() { return this.row[2]; }
        ownText() { return this.row[3]; }
        html() { return this.row[4]; }
        outerHtml() { return this.row[5]; }
        select(css) { return select('elements', '@css:' + css, this.outerHtml()); }
    }

    function elements(nodes, live) {
        if (live) Object.defineProperties(nodes, {
            add: {value(node) {
                if (!(node instanceof Element)) throw Error('expected an element');
                this.push(node);
                return true;
            }},
            remove: {value(index) {
                if (arguments.length) return this.splice(index, 1)[0];
                for (const node of this) node.remove();
                return this;
            }},
            removeAttr: {value(key) {
                for (const node of this) node.removeAttr(key);
                return this;
            }},
            eq: {value(i) { return elements(this[i] ? [this[i]] : [], true); }}
        });
        return Object.defineProperties(list(nodes), {
            contains: {value(node) { return this.includes(node); }},
            hasAttr: {value(key) { return this.some(node => node.hasAttr(key)); }},
            attr: {value(key, value) {
                if (!live || arguments.length < 2)
                    return this.find(node => node.hasAttr(key))?.attr(key) ?? '';
                for (const node of this) node.attr(key, value);
                return this;
            }},
            text: {value() { return this.map(node => node.text()).join(' '); }},
            html: {value() { return this.map(node => node.html()).join('\n'); }},
            outerHtml: {value() { return this.map(node => node.outerHtml()).join('\n'); }},
            select: {value(css) {
                if (!live) return select('elements', '@css:' + css, this.outerHtml());
                // A constructed list may contain roots from several documents.
                const matches = new Set();
                for (const root of this) for (const child of root.select(css)) matches.add(child);
                return elements(Array.from(matches), true);
            }},
            toString: {value() { return this.outerHtml(); }}
        });
    }

    function source(value) {
        if (typeof value === 'string') return value;
        if (value && typeof value.outerHtml === 'function') return value.outerHtml();
        return JSON.stringify(value);
    }
    function select(kind, rule, content, urls) {
        const input = content ?? document;
        rule = String(rule ?? '');
        // A bare field on an explicit element refers to that element itself.
        if ((kind === 'string' || kind === 'list') && input && typeof input.outerHtml === 'function'
            && /^[\w:-]+(?:##|$)/.test(rule)) {
            if (!urls && !rule.includes('##') && rule !== 'textNodes') {
                const nodes = input instanceof Element ? [input] : input;
                const values = nodes.map(node => {
                    if (rule === 'text') return node.text();
                    if (rule === 'ownText') return node.ownText();
                    if (rule === 'html' || rule === 'all') return node.outerHtml();
                    return node.attr(rule);
                }).filter(Boolean);
                return kind === 'string' ? values.join('\n') : list(values);
            }
            rule = '@css:body > *@' + rule;
        }
        const rows = JSON.parse(query(source(input), rule, kind, base, !!urls));
        if (kind === 'string') return urls ? (rows[0] || base) : rows.join('\n');
        if (kind === 'list') return list(rows);
        if (rows.json) return kind === 'element' ? (rows.json[0] ?? null) : list(rows.json);
        return rows.length && typeof rows[0] === 'string' ? list(rows) : elements(rows.map(row => new Snapshot(row)));
    }
    java.setContent = function (value, address) {
        if (value == null) throw new Error('Empty document');
        document = value;
        if (address != null) base = String(address);
        return java;
    };
    java.getString = (rule, value, urls) => select('string', rule, typeof value === 'boolean' ? null : value, urls);
    java.getStringList = (rule, value, urls) => select('list', rule, value, urls);
    java.getElement = rule => select('element', rule);
    java.getElements = rule => select('elements', rule);

    // Parsed documents own their markup. They never replace java.setContent's
    // current document, even when a rule inspects several responses at once.
    function parse(html) {
        return bindDocument(openDocument(String(html ?? '')), false);
    }
    function bindDocument(read, field) {
        // Slot numbers are local to a document. Reuse the same wrapper
        // across CSS and tree navigation, including for detached subtrees.
        const handles = new Map();
        function wrap(slot) {
            if (slot == null) return null;
            slot = Number(slot);
            if (!handles.has(slot)) handles.set(slot, new ParsedElement(slot));
            return handles.get(slot);
        }
        function related(slot, op, arg = '') {
            if (op === 'select' && !arg) return elements([], true);
            const ids = read(slot, op, arg);
            return elements(ids ? JSON.parse(ids).map(wrap) : [], true);
        }
        class ParsedElement extends Element {
            constructor(slot) { super(); Object.defineProperty(this, 'slot', {value: slot}); }
            // Only handles from a single document can be reused together.
            [saveRows](rows) {
                for (const item of rows) if (handles.get(item.slot) !== item) return null;
                return read(null, 'saveRows', JSON.stringify(rows.map(node => node.slot)));
            }
            parent() { return wrap(read(this.slot, 'parent', '')); }
            parentNode() { return this.parent(); }
            parents() { return related(this.slot, 'parents'); }
            children() { return related(this.slot, 'children'); }
            child(i) { return this.children().get(i); }
            elementSiblingIndex() { return Number(read(this.slot, 'elementSiblingIndex', '')); }
            previousElementSibling() { return wrap(read(this.slot, 'previousElementSibling', '')); }
            nextElementSibling() { return wrap(read(this.slot, 'nextElementSibling', '')); }
            siblingElements() {
                return elements((this.parent()?.children() ?? []).filter(node => node !== this), true);
            }
            tagName() { return read(this.slot, 'tagName', ''); }
            id() { return this.attr('id'); }
            className() { return this.attr('class').trim(); }
            hasClass(name) { return String(name) !== '' && this.className().split(/\s+/).includes(String(name)); }
            hasAttr(key) { return read(this.slot, 'attr', String(key).toLowerCase()) != null; }
            attr(key, value) {
                key = String(key).toLowerCase();
                if (arguments.length < 2) return read(this.slot, 'attr', key) ?? '';
                if (value === false) return this.removeAttr(key);
                read(this.slot, 'setAttr', key, value === true ? '' : String(value));
                return this;
            }
            removeAttr(key) {
                read(this.slot, 'removeAttr', String(key).toLowerCase());
                return this;
            }
            text(value) {
                if (!arguments.length) return read(this.slot, 'text', '');
                read(this.slot, 'setText', String(value));
                return this;
            }
            ownText() { return read(this.slot, 'ownText', ''); }
            html() { return read(this.slot, 'html', ''); }
            outerHtml() { return read(this.slot, 'outerHtml', ''); }
            select(css) { return related(this.slot, 'select', String(css ?? '').trim()); }
            remove() { read(this.slot, 'remove', ''); }
        }
        if (field) {
            const id = JSON.parse(read(null, 'row', ''));
            if (Array.isArray(id)) {
                return elements(id.map(wrap), true);
            }
            if (id == null) throw Error('missing row');
            const node = wrap(id);
            // Earlier Kindle scripts use string operations on the row HTML.
            // Keep those operations local to result, without changing String.
            const result = new Proxy(node, {
                get(target, key, receiver) {
                    if (key in target) return Reflect.get(target, key, receiver);
                    const html = target.outerHtml();
                    const value = html[key];
                    return typeof value === 'function' ? value.bind(html) : value;
                }
            });
            handles.set(id, result);
            return result;
        }
        return {
            createElement(tag) { return wrap(read(null, 'createElement', String(tag).toLowerCase())); },
            select(css) { return related(null, 'select', String(css ?? '').trim()); },
            selectFirst(css) { return this.select(css).first(); },
            title() { return this.select('title').text(); },
            body() { return this.selectFirst('body'); },
            text() { return this.select('body').text(); },
            outerHtml() { return read(null, 'html', ''); },
            html() { return this.outerHtml(); },
            toString() { return this.outerHtml(); }
        };
    }
    return {
        jsonRows(text) {
            const rows = list(JSON.parse(text));
            // Also accept older rules that start by calling JSON.parse(result).
            return Object.defineProperty(rows, 'toString', {value() { return JSON.stringify(this); }});
        },
        fieldElement() { return bindDocument(openDocument(null), true); },
        Jsoup: {parse, parseBodyFragment(html) { return parse('<body>' + String(html ?? '') + '</body>'); }},
        nodes: {Element},
        select: {Elements: function (items) {
            return elements(items instanceof Element ? [items] : Array.from(items ?? []), true);
        }}
    };
})
