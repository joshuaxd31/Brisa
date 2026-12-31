// Embedded by script.c. All DOM allocations count against the page's VM heap.
(function (source, external, now, address) {
    'use strict';
    const win = globalThis, MapType = Map;
    const empty = /^(area|base|br|col|embed|hr|img|input|link|meta|param|source|track|wbr)$/;
    const raw = /^(script|style|title|textarea|noscript|iframe|xmp)$/;
    // Defer uncommon prototypes, including their method closures, until use.
    function lazy(key,make) {
        const set=value=>Object.defineProperty(win,key,{configurable:true,enumerable:true,writable:true,value});
        Object.defineProperty(win,key,{configurable:true,enumerable:true,set,get(){
            const value=make(); set(value); return value;
        }});
    }
    // Element factories must keep their original prototype even if page code
    // replaces a global constructor before the first node of that type.
    function elementClass(key,make) {
        let ctor;
        const get=()=>ctor ??= make();
        lazy(key,get);
        return get;
    }
    let scripts = [], cursor = null, dirty = true, targets = null, timers = null;
    let serial = 0, nextScript = 0, moduleTurn = false;
    let files = null, srcSlot = 0, moduleSlot = 0;
    if (typeof external === 'object') {
        files = external;
        external = null;
    }
    let timerId = 0, callbacks = 0, hasHandler = false, frames;
    const entities = {amp:'&', lt:'<', gt:'>', quot:'"', apos:"'", nbsp:'\xa0'};
    // QuickJS slices over 1024 bytes can pin the entire input. Join copies
    // their contents, including the wide-string case (two bytes per unit).
    function own(s) { return s.length > 512 ? [s].join('') : s; }
    function decode(s) {
        if (!s.includes('&')) return s;
        return s.replace(/&(amp|lt|gt|quot|apos|nbsp|#x[\da-f]+|#\d+);/gi, (all, key) => {
            if (key[0] !== '#') return entities[key.toLowerCase()];
            const n = Number(key.slice(1).replace(/^x/i, '0x'));
            return n > 0 && n <= 0x10ffff && !(n >= 0xd800 && n <= 0xdfff) ? String.fromCodePoint(n) : '\ufffd';
        });
    }
    function escape(s) {
        return s.replaceAll('&','&amp;').replaceAll('<','&lt;').replaceAll('>','&gt;');
    }
    function listen(obj, type, fn, options, remove = false) {
        if (typeof fn !== 'function' && (!fn || typeof fn !== 'object')) return;
        const key = options === true || options?.capture ? '_capture' : '_events';
        const events = remove ? obj[key] : (obj[key] ??= Object.create(null));
        const old = events?.[type];
        // Delegating roots typically register just one listener per phase.
        // Only allocate a collection when a second listener needs it.
        if (remove) {
            if (old === fn || (old instanceof Set && old.delete(fn) && !old.size)) delete events[type];
        } else if (!old) events[type] = fn;
        else if (old instanceof Set) old.add(fn);
        else if (old !== fn) events[type] = new Set([old,fn]);
        if (type === 'click' || type === 'dblclick' || type === 'input' || type === 'change' || type === 'submit' || type === 'keydown' || type === 'keyup' || type === 'popstate' || type === 'hashchange') dirty = true;
    }
    function handles(obj, type) {
        return obj['on'+type] || obj._events?.[type] || obj._capture?.[type];
    }
    function invoke(obj, e, capture) {
        e.currentTarget = obj;
        e.eventPhase = obj === e.target ? 2 : capture ? 1 : 3;
        const listeners = (capture ? obj._capture : obj._events)?.[e.type];
        const handler = !capture && obj['on'+e.type];
        if (typeof handler === 'function') {
            try { if (handler.call(obj,e) === false) e.preventDefault(); } catch {}
        }
        if (e._immediate) return;
        if (listeners instanceof Set) {
            for (const fn of [...listeners]) if (listeners.has(fn)) {
                notify(fn,obj,e);
                if (e._immediate) break;
            }
        } else if (listeners) notify(listeners,obj,e);
    }
    function notify(listener,obj,event) {
        try {
            if (typeof listener==='function') listener.call(obj,event);
            else listener.handleEvent(event);
        } catch {}
    }
    class Event {
        constructor(type, options={}) {
            this.type=String(type); this.bubbles=!!options.bubbles; this.cancelable=!!options.cancelable;
            this.composed=!!options.composed; this.defaultPrevented=false; this.target=null;
        }
        preventDefault() { if (this.cancelable) this.defaultPrevented=true; }
        stopPropagation() { this.cancelBubble=true; }
        stopImmediatePropagation() { this.cancelBubble=this._immediate=true; }
        composedPath() { return this._path?.slice() || []; }
    }
    class CustomEvent extends Event {
        constructor(type,options={}) { super(type,options); this.detail=options.detail ?? null; }
    }
    class EventTarget {
        addEventListener(type,fn,options) { listen(this,type,fn,options); }
        removeEventListener(type,fn,options) { listen(this,type,fn,options,true); }
        dispatchEvent(event) {
            if (!(event instanceof Event) || !event.type || event._path) throw new TypeError('event');
            return dispatch(this,event);
        }
    }
    function emit(target, type, bubble, fields) {
        const e = new Event(type,{bubbles:bubble,composed:true,
            cancelable:type === 'click' || type === 'dblclick' || type === 'keydown'});
        if (type === 'click' || type === 'dblclick') { e.button = 0; e.detail = type === 'dblclick' ? 2 : 1; }
        if (type === 'keydown' || type === 'keyup') {
            e.key = e.code = 'Enter';
            e.keyCode = e.which = 13;
            e.repeat = e.altKey = e.ctrlKey = e.metaKey = e.shiftKey = false;
        }
        if (fields) Object.assign(e,fields);
        return dispatch(target,e);
    }
    function dispatch(target,e) {
        // Keep the original propagation path even if a handler moves the target.
        e.target=target;
        const path = e._path=[];
        for (let obj = target; obj; obj = obj === doc ? win : obj.parentNode || (e.composed && obj._host)) {
            path.push(obj);
            if (obj === win) break;
        }
        for (let i = path.length-1; i >= 0 && !e.cancelBubble; --i) invoke(path[i],e,true);
        for (let i = 0; i < (e.bubbles ? path.length : 1) && !e.cancelBubble; ++i) invoke(path[i],e,false);
        e._path=null;
        e.cancelBubble=e._immediate=false;
        e.currentTarget = null;
        e.eventPhase = 0;
        return !e.defaultPrevented;
    }
    function disabledControl(node) {
        return (node._tag === 'input' || node._tag === 'button') && node.disabled;
    }
    function radioPeer(node) {
        if (!node.name) return null;
        const parent=node.closest('form');
        return query(node.getRootNode(),n=>n!==node && n._tag==='input' && n.type==='radio' &&
            n.name===node.name && n.checked && n.closest('form')===parent);
    }
    function click(node) {
        if (disabledControl(node)) return;
        const radio=node._tag==='input' && node.type==='radio';
        if (!radio && (node._tag !== 'input' || node.type !== 'checkbox')) {
            if (!emit(node,'click',true)) return;
            if (node._tag==='a' && routed(node)) changeHash(node.getAttribute('href'));
            else if (submitButton(node) && node.isConnected && !disabledControl(node)) node.form?.requestSubmit(node);
            return;
        }
        // Click handlers see the tentative state. Cancellation rolls it back.
        // Native edits must bypass any JS wrappers installed on the instance.
        const before = node.checked, other=radio && !before && radioPeer(node);
        if (other) other._checked=false;
        node._checked = radio || !before;
        dirty = true;
        if (!emit(node, 'click', true)) { node._checked = before; if (other) other._checked=true; return; }
        if (radio && before) return;
        emit(node, 'input', true);
        emit(node, 'change', true);
    }
    function inlineHandler(node, key, text) {
        if (key !== 'onclick' && key !== 'ondblclick' && key !== 'onload' && key !== 'oninput' && key !== 'onchange' && key !== 'onsubmit' && key !== 'onkeydown' && key !== 'onkeyup') return;
        if (node.ownerDocument?._inert) return;
        try { node[key] = text ? new Function('event', text) : null; } catch { node[key] = null; }
        if (node[key]) hasHandler = true;
    }

    // Selector subset: simple compounds, descendants, comma lists and [attr=value].
    // Compile each compound once per query. Re-tokenizing for every node in
    // a table makes even a short descendant selector exhaust a click turn.
    function hasClass(value,name) {
        if (value===name) return true;
        for (let i=value.indexOf(name);i>=0;i=value.indexOf(name,i+1)) {
            const end=i+name.length;
            if ((!i || /[\t\n\f\r ]/.test(value[i-1])) &&
                (end===value.length || /[\t\n\f\r ]/.test(value[end]))) return true;
        }
        return false;
    }
    function compound(selector) {
        const basic=/^([\w-]+)?(?:\.([\w-]+))?$/.exec(selector);
        if (basic && selector) {
            const tag=basic[1]?.toLowerCase(), cls=basic[2];
            if (!cls) return n=>n._tag===tag;
            return n=>(!tag || n._tag===tag) && hasClass(n.className,cls);
        }
        const parts = /([#.])([\w-]+)|\[([\w:-]+)(?:=["']?([^\]"']*)["']?)?\]|(\*|[\w-]+)|(:checked)/y;
        const tests=[];
        for (let p = 0; p < selector.length; p = parts.lastIndex) {
            const m = parts.exec(selector);
            if (!m) return ()=>false;
            const [,prefix,key,attr,value,tag]=m;
            if (prefix==='#') tests.push(n=>n.id===key);
            else if (prefix==='.') tests.push(n=>hasClass(n.className,key));
            else if (attr) tests.push(n=>value==null ? n.hasAttribute(attr) : n.getAttribute(attr)===value);
            else if (tag) {
                const name=tag.toLowerCase();
                if (name!=='*') tests.push(n=>n._tag===name);
            } else tests.push(n=>n._tag==='input' && (n.type==='checkbox' || n.type==='radio') && n.checked);
        }
        if (tests.length===1) return tests[0];
        return node=>{
            for (let i=0;i<tests.length;i++) if (!tests[i](node)) return false;
            return !!selector;
        };
    }
    function descendant(selector) {
        const parts=selector.trim().split(/\s+/).map(compound);
        if (parts.length===1) return parts[0];
        return node=>{
            let i = parts.length - 1;
            if (!parts[i](node)) return false;
            while (i > 0) {
                i--;
                do { node = node.parentNode; if (!node?._tag) return false; }
                while (!parts[i](node));
            }
            return true;
        };
    }
    function predicate(selector) {
        const groups=String(selector).split(',').map(descendant);
        return groups.length===1 ? groups[0] : node=>groups.some(test=>test(node));
    }
    // Empty and text-only nodes need no child array. Promote on the first
    // element or second text run; distinct runs must decode independently.
    function push(node, child) {
        const kids = node._kids;
        if (kids === null) node._kids = typeof child === 'string' ? child : [child];
        else if (typeof kids === 'string') node._kids = [kids, child];
        else kids.push(child);
    }
    function childArray(node) {
        const kids = node._kids;
        return kids === null ? [] : typeof kids === 'string' ? [kids] : kids;
    }
    const isElement = child => typeof child !== 'string' && child.nodeType === 1;
    const textOf = child => typeof child === 'string' ? decode(child) : child.nodeType === 8 ? '' : child.textContent;

    // Parsed text stays compact until code asks for a node reference. Once
    // exposed, the same object survives moves and data or nodeValue writes.
    function childAt(parent, index) {
        const kids = parent._kids;
        if (kids === null || index < 0) return null;
        const single = typeof kids === 'string';
        const child = single ? (index === 0 ? kids : null) : kids[index];
        if (typeof child !== 'string') return child ?? null;
        const node = new Text(decode(child));
        node.parentNode = parent;
        if (single) parent._kids = [node]; else kids[index] = node;
        return node;
    }
    function adjacent(node, step, elements) {
        const parent = node.parentNode, kids = parent?._kids;
        if (!Array.isArray(kids)) return null;
        const pos = kids.indexOf(node);
        if (pos < 0) return null;
        for (let i = pos+step; i >= 0 && i < kids.length; i += step) {
            if (!elements || isElement(kids[i])) return childAt(parent, i);
        }
        return null;
    }

    // Keep recursive walkers outside each call: self-referencing closures
    // otherwise hold on to results and output buffers until a cycle GC.
    function find(parent, test, out) {
        const kids = parent._kids;
        if (kids === null || typeof kids === 'string') return null;
        for (let i=0;i<kids.length;i++) {
            const child=kids[i];
            if (!isElement(child)) continue;
            if (test(child)) {
                if (!out) return child;
                out.push(child);
            }
            if (child._tag !== 'template' && child._kids !== null && typeof child._kids !== 'string') {
                const hit = find(child, test, out);
                if (hit) return hit;
            }
        }
        return null;
    }
    function query(root, test, all = false) {
        const out = all ? [] : null;
        return find(root, test, out) || out;
    }

    // Share the accessors and proxy traps, binding only methods actually
    // read by the page. A saved method still works without its receiver.
    const owner = Symbol();
    function shared(api) {
        const props = Object.getOwnPropertyDescriptors(api);
        for (const k of Reflect.ownKeys(props)) {
            const fn = props[k].value;
            if (typeof fn !== 'function') continue;
            function save(value) {
                Object.defineProperty(this, k, {value, writable:true, enumerable:true, configurable:true});
            }
            props[k] = {
                enumerable:true, configurable:true, set:save,
                get() {
                    const value = fn.bind(this);
                    save.call(this, value);
                    return value;
                }
            };
        }
        return props;
    }
    function view(node, props) {
        return Object.defineProperties(Object.defineProperty({}, owner, {value:node}), props);
    }
    const hyphenate = c => '-'+c.toLowerCase();
    const cssKey = k => String(k).replace(/[A-Z]/g, hyphenate);
    function rules(node) {
        const style = node._a?.style;
        if (!style) return null;
        const map = new MapType();
        for (const rule of style.split(';')) {
            const i = rule.indexOf(':');
            if (i > 0) map.set(rule.slice(0,i).trim().toLowerCase(), rule.slice(i+1).trim());
        }
        return map;
    }
    function getStyle(node, k) {
        const map = rules(node), key = cssKey(k);
        return map?.get(key) || '';
    }
    function setStyle(node, k, v) {
        const map = rules(node), key = cssKey(k), remove = v == null || v === '';
        if (!map) {
            node.setAttribute('style', remove ? '' : key+':'+String(v));
            return;
        }
        if (remove) map.delete(key); else map.set(key, String(v));
        const parts = [];
        for (const [key,value] of map) parts.push(key+':'+value);
        node.setAttribute('style', parts.join(';'));
    }
    let styleAPI, classAPI;
    const styleProps = () => styleAPI ??= shared({
        getPropertyValue(k) { return getStyle(this[owner], k); },
        setProperty(k, v) { setStyle(this[owner], k, v); },
        removeProperty(k) {
            const node = this[owner], old = getStyle(node, k);
            setStyle(node, k, '');
            return old;
        }
    });
    const styleHandler = {
        get(a, k) { return k === 'cssText' ? a[owner]._a?.style || '' : a[k] ?? getStyle(a[owner], k); },
        set(a, k, v) {
            if (k === 'cssText') a[owner].setAttribute('style', v); else setStyle(a[owner], k, v);
            return true;
        }
    };

    const tokens = value => String(value).split(/[\t\n\f\r ]+/).filter(Boolean);
    function classes(node) {
        const value = node.className;
        return value === '' ? new Set() : new Set(tokens(value));
    }
    function update(node, add, names) {
        const set = classes(node);
        for (let name of names) {
            name = String(name);
            if (!name || /[\t\n\f\r ]/.test(name)) throw new Error('invalid class');
            if (add) set.add(name); else set.delete(name);
        }
        if (set.size || node.hasAttribute('class')) node.className = [...set].join(' ');
    }
    const classProps = () => classAPI ??= shared({
        get length() { return classes(this[owner]).size; },
        contains(name) { return classes(this[owner]).has(String(name)); },
        item(i) { return [...classes(this[owner])][i] ?? null; },
        add(...names) { update(this[owner], true, names); },
        remove(...names) { update(this[owner], false, names); },
        toggle(name, force) {
            const has = this.contains(name), on = force === undefined ? !has : !!force;
            if (has !== on) update(this[owner], on, [name]);
            return on;
        },
        [Symbol.iterator]() { return classes(this[owner]).values(); },
        toString() { return this[owner].className; }
    });

    const dataKey = key => 'data-'+cssKey(key);
    const datasetHandler = {
        get(a, k) { return typeof k === 'string' ? a[owner].getAttribute(dataKey(k)) ?? undefined : undefined; },
        has(a, k) { return typeof k === 'string' && a[owner].hasAttribute(dataKey(k)); },
        set(a, k, v) {
            if (typeof k !== 'string' || /-[a-z]/.test(k)) throw new Error('dataset name');
            a[owner].setAttribute(dataKey(k), v);
            return true;
        },
        deleteProperty(a, k) {
            if (typeof k === 'string') a[owner].removeAttribute(dataKey(k));
            return true;
        },
        ownKeys(a) {
            return Object.keys(a[owner]._a || {}).filter(k => k.startsWith('data-'))
                .map(k => k.slice(5).replace(/-([a-z])/g, (_, c) => c.toUpperCase()));
        },
        getOwnPropertyDescriptor(a, k) {
            if (this.has(a, k)) return {value:this.get(a, k), enumerable:true, configurable:true, writable:true};
        }
    };
    class NodeList {
        constructor(parent) { this[owner] = parent; }
        get length() {
            const kids = this[owner]._kids;
            return kids === null ? 0 : typeof kids === 'string' ? 1 : kids.length;
        }
        item(i) { return childAt(this[owner], i >>> 0); }
        forEach(fn, receiver) { Array.prototype.forEach.call(this, fn, receiver); }
        *[Symbol.iterator]() { for (let i=0; i<this.length; i++) yield this.item(i); }
    }
    const listHandler = {
        get(a,k) { return typeof k === 'string' && /^\d+$/.test(k) ? a.item(k) ?? undefined : a[k]; },
        has(a,k) { return typeof k === 'string' && /^\d+$/.test(k) ? +k < a.length : k in a; }
    };
    // Only observed subtrees materialize text nodes for mutation records.
    let observations = 0;
    lazy('MutationObserver',()=>class MutationObserver {
        constructor(fn) {
            if (typeof fn !== 'function') throw new TypeError('callback');
            this._fn=fn; this._targets=new Set(); this._records=[];
        }
        observe(target,options) {
            if (!(target instanceof Node)) throw new TypeError('target');
            const o={...options};
            o.attributes ??= !!(o.attributeOldValue || o.attributeFilter);
            o.characterData ??= !!o.characterDataOldValue;
            if (!o.childList && !o.attributes && !o.characterData) throw new TypeError('options');
            if (!this._targets.has(target)) {
                if (observations>=128) throw new RangeError('observer limit');
                observations++; this._targets.add(target);
            }
            (target._observers ??= new MapType()).set(this,o);
        }
        disconnect() {
            for (const t of this._targets) { t._observers.delete(this); observations--; }
            this._targets.clear(); this._records=[];
        }
        takeRecords() { const list=this._records; this._records=[]; return list; }
        _queue(record) {
            if (this._records.length>=512) throw new RangeError('mutation limit');
            this._records.push(record);
            if (this._pending) return;
            this._pending=true;
            Promise.resolve().then(()=>{
                this._pending=false;
                if (this._records.length) this._fn(this.takeRecords(),this);
            });
        }
    });
    function mutation(target,type,added,removed,name=null,old=null) {
        let seen;
        for (let n=target; n; n=n.parentNode) if (n._observers) {
            for (const [observer,o] of n._observers) {
                if (!o[type] || (n!==target && !o.subtree) || seen?.has(observer)) continue;
                if (name && o.attributeFilter && !o.attributeFilter.includes(name)) continue;
                (seen ??= new Set()).add(observer);
                observer._queue({target,type,addedNodes:added || [],removedNodes:removed || [],attributeName:name,
                    oldValue:(name ? o.attributeOldValue : o.characterDataOldValue) ? old : null});
            }
        }
    }
    // Connected nodes inherit ownership from the root. Only detached roots
    // outside the main document need an extra property.
    function owned(node,d) {
        if (d && d!==doc) node._doc=d;
        else if (node._doc) delete node._doc;
        return node;
    }
    class Node extends EventTarget {
        constructor() {
            super();
            if (++serial > 16384) throw new RangeError('node limit');
            this._serial = serial;
            this.parentNode = null;
        }
        get ownerDocument() {
            if (this.nodeType===9) return null;
            const root=this.getRootNode({composed:true});
            return root.nodeType===9 ? root : root._doc || doc;
        }
        get parentElement() { return this.parentNode?._tag ? this.parentNode : null; }
        get firstChild() { return this._kids == null ? null : childAt(this,0); }
        get lastChild() { return this._kids == null ? null : childAt(this,Array.isArray(this._kids) ? this._kids.length-1 : 0); }
        get previousSibling() { return adjacent(this,-1,false); }
        get nextSibling() { return adjacent(this,1,false); }
        get previousElementSibling() { return adjacent(this,-1,true); }
        get nextElementSibling() { return adjacent(this,1,true); }
        get isConnected() { return this.getRootNode({composed:true}) === doc; }
        getRootNode(options) {
            let node=this;
            while (node.parentNode || (options?.composed && node._host)) node=node.parentNode || node._host;
            return node;
        }
        contains(other) { for (let n=other; n; n=n.parentNode) if (n === this) return true; return false; }
        before(...nodes) {
            const parent=this.parentNode;
            if (!parent) return;
            let ref=this;
            while (ref && nodes.includes(ref)) ref=ref.nextSibling;
            for (const n of nodes) parent.insertBefore(n instanceof Node ? n : new Text(n),ref);
        }
        after(...nodes) {
            const parent=this.parentNode;
            if (!parent) return;
            let ref=this.nextSibling;
            while (ref && nodes.includes(ref)) ref=ref.nextSibling;
            for (const n of nodes) parent.insertBefore(n instanceof Node ? n : new Text(n),ref);
        }
        remove() {
            const parent = this.parentNode;
            if (!parent) return;
            const kids = parent._kids, index = kids.indexOf(this);
            if (index < 0) throw new Error('missing child');
            kids.splice(index, 1);
            if (!kids.length) parent._kids = null;
            else if (kids.length === 1 && typeof kids[0] === 'string') parent._kids = kids[0];
            if (doc._focused && this.contains(doc._focused)) doc._focused = null;
            owned(this,this.ownerDocument);
            this.parentNode = null;
            dirty = true;
            if (observations) mutation(parent,'childList',null,[this]);
            if (definitions) lifecycle(this);
        }
        replaceWith(...nodes) {
            const parent = this.parentNode;
            if (!parent) return;
            let next = this.nextSibling;
            while (next && nodes.includes(next)) next = next.nextSibling;
            for (const n of nodes) if (n instanceof Node && n.contains(parent)) throw new Error('cycle');
            this.remove();
            for (const n of nodes) parent.insertBefore(n instanceof Node ? n : new Text(n), next);
        }
    }
    Object.assign(Node, {ELEMENT_NODE:1, TEXT_NODE:3, COMMENT_NODE:8, DOCUMENT_NODE:9, DOCUMENT_FRAGMENT_NODE:11});
    class Text extends Node {
        constructor(value='') { super(); this._data = String(value); }
        get nodeName() { return '#text'; }
        get nodeType() { return 3; }
        get data() { return this._data; }
        set data(v) {
            const old=this._data; this._data = String(v ?? ''); dirty = true;
            if (observations) mutation(this,'characterData',null,null,null,old);
        }
        get length() { return this._data.length; }
        get textContent() { return this.data; }
        set textContent(v) { this.data = v; }
        get nodeValue() { return this.data; }
        set nodeValue(v) { this.data = v; }
        cloneNode(deep,d=this.ownerDocument) { return owned(new Text(this.data),d); }
    }
    class Comment extends Text {
        get nodeName() { return '#comment'; }
        get nodeType() { return 8; }
        cloneNode(deep,d=this.ownerDocument) { return owned(new Comment(this.data),d); }
    }
    const htmlNS = 'http://www.w3.org/1999/xhtml';
    let definitions, constructors, waiting, upgrading, hasInertDocument=false;
    lazy('CSSStyleSheet',()=>class CSSStyleSheet {
        constructor() { this._css=''; }
        replaceSync(source) {
            if (this._owner) this._owner.textContent=source;
            else this._css=String(source);
        }
        async replace(source) { this.replaceSync(source); return this; }
        get cssRules() {
            const css=this._owner?.textContent ?? this._css;
            return (css.match(/[^{}]+\{[^{}]*\}/g) || []).map(cssText=>({cssText:cssText.trim()}));
        }
    });
    class Element extends Node {
        constructor(tag, attrs = null) {
            if (upgrading && new.target===upgrading._definition.ctor) {
                const node=upgrading; upgrading=null;
                return node;
            }
            super();
            const def=constructors?.get(new.target);
            if (def) { this._definition=def; tag=def.name; }
            this._tag = tag;
            this._a = attrs;
            this._kids = null;
        }
        get nodeType() { return 1; }
        get nodeName() { return this.tagName; }
        get nodeValue() { return null; }
        get localName() { return this._tag; }
        get namespaceURI() { return this._ns === undefined ? htmlNS : this._ns; }
        get childNodes() { return this._list ??= new Proxy(new NodeList(this), listHandler); }
        hasChildNodes() { return this._kids !== null; }
        get attributes() { return this._a ? Object.keys(this._a).map(name => ({name,value:this._a[name]})) : []; }
        get dataset() { return this._dataset ??= new Proxy({[owner]:this},datasetHandler); }
        get defaultValue() { return this._tag === 'textarea' ? this.textContent : this._a?.value || ''; }
        set defaultValue(v) { if (this._tag === 'textarea') this.textContent = v; else this.setAttribute('value',v); }
        get content() {
            if (this._tag !== 'template') return this._a?.content;
            if (!this._content) {
                this._content = this.ownerDocument.createDocumentFragment();
                insert(this._content, this);
            }
            return this._content;
        }
        get tagName() { return this._tag.toUpperCase(); }
        get children() { return Array.isArray(this._kids) ? this._kids.filter(isElement) : []; }
        get firstElementChild() { return Array.isArray(this._kids) ? this._kids.find(isElement) || null : null; }
        get lastElementChild() { return Array.isArray(this._kids) ? this._kids.findLast(isElement) || null : null; }
        get childElementCount() {
            let count = 0;
            if (Array.isArray(this._kids)) for (const c of this._kids) if (isElement(c)) count++;
            return count;
        }
        get classList() { return this._classList ??= view(this, classProps()); }
        get id() { return this._a?.id || ''; }
        set id(v) { this.setAttribute('id', v); }
        get className() { return this._a?.class || ''; }
        set className(v) { this.setAttribute('class', v); }
        get htmlFor() { return this.getAttribute('for') || ''; }
        set htmlFor(v) { this.setAttribute('for',v); }
        get shadowRoot() { return this._shadow?.mode==='open' ? this._shadow : null; }
        attachShadow({mode}) {
            if (this._shadow || this.nodeType!==1 || (mode!=='open' && mode!=='closed')) throw new Error('shadow root');
            dirty=true;
            return this._shadow=new (shadowClass())(this,mode);
        }
        get defaultChecked() { return this.hasAttribute('checked'); }
        set defaultChecked(v) { if (v) this.setAttribute('checked',''); else this.removeAttribute('checked'); }
        get checked() { return this._checked ?? this.defaultChecked; }
        set checked(v) {
            if (v && this._tag==='input' && this.type==='radio') {
                const other=radioPeer(this); if (other) other._checked=false;
            }
            this._checked = !!v; dirty = true;
        }
        get disabled() { return this.hasAttribute('disabled'); }
        set disabled(v) { if (v) this.setAttribute('disabled',''); else this.removeAttribute('disabled'); }
        get readOnly() { return this.hasAttribute('readonly'); }
        set readOnly(v) { if (v) this.setAttribute('readonly',''); else this.removeAttribute('readonly'); }
        get required() { return this.hasAttribute('required'); }
        set required(v) { if (v) this.setAttribute('required',''); else this.removeAttribute('required'); }
        get value() {
            if (this._tag==='textarea') return this._value ?? this.textContent.replace(/\r\n?/g,'\n');
            return this._value ?? this._a?.value ?? (this._tag==='input' && (this.type==='checkbox' || this.type==='radio') ? 'on' : '');
        }
        set value(v) {
            if (textInput(this)) setTextValue(this,String(v ?? ''));
            else this.setAttribute('value',v);
        }
        get name() { return this._a?.name || ''; }
        set name(v) { this.setAttribute('name', v); }
        get type() {
            const type = this._a?.type || '';
            if (this._tag === 'input') return type.toLowerCase() || 'text';
            if (this._tag === 'button') return type.toLowerCase() || 'submit';
            return type;
        }
        set type(v) { this.setAttribute('type', v); }
        get style() { return this._style ??= new Proxy(view(this, styleProps()), styleHandler); }
        getBoundingClientRect() {
            if (!this.isConnected) return rect();
            if (!this._measure) { this._measure=true; dirty=true; }
            return bounds(this);
        }
        get sheet() {
            if (this._tag!=='style') return null;
            return this._sheet ??= Object.assign(new CSSStyleSheet(),{_owner:this});
        }
        set style(v) { this.setAttribute('style', v); }
        getAttribute(k) { k = String(k).toLowerCase(); return this._a?.[k] ?? null; }
        hasAttribute(k) { return this.getAttribute(k) !== null; }
        hasAttributes() { return !!this._a && Object.keys(this._a).length>0; }
        getAttributeNames() { return this._a ? Object.keys(this._a) : []; }
        toggleAttribute(k, force) {
            const old=this.hasAttribute(k), on=force===undefined ? !old : !!force;
            if (old!==on) { if (on) this.setAttribute(k,''); else this.removeAttribute(k); }
            return on;
        }
        setAttribute(k,v) {
            k = String(k).toLowerCase();
            if (!/^[^\s"'<>/=]+$/.test(k)) throw new Error('attribute name');
            v = String(v);
            const old=this._a?.[k] ?? null;
            (this._a ??= Object.create(null))[k] = v;
            inlineHandler(this, k, v);
            dirty = true;
            if (observations) mutation(this,'attributes',null,null,k,old);
            if (this._definition) attributeChanged(this,k,old,v);
        }
        removeAttribute(k) {
            k = String(k).toLowerCase();
            if (this._a && k in this._a) {
                const old=this._a[k];
                delete this._a[k];
                if (!Object.keys(this._a).length) this._a = null;
                if (observations) mutation(this,'attributes',null,null,k,old);
                if (this._definition) attributeChanged(this,k,old,null);
            }
            inlineHandler(this, k, '');
            dirty = true;
        }
        get textContent() {
            const kids = this._kids;
            return kids === null ? '' : typeof kids === 'string' ? decode(kids) : kids.map(textOf).join('');
        }
        set textContent(v) {
            const text = String(v ?? '');
            this._clear();
            if (text) {
                if (observations) this.appendChild(new Text(text));
                else push(this, escape(text));
            }
        }
        get innerText() { return this.textContent; }
        set innerText(v) { this.textContent = v; }
        get innerHTML() { return serialize(this._content || this, false); }
        get outerHTML() { return serialize({_kids:[this]},false); }
        set outerHTML(html) {
            if (!this.parentNode) return;
            const frag=this.ownerDocument.createDocumentFragment();
            parse(String(html ?? ''),frag,false,!!frag.ownerDocument._inert);
            this.replaceWith(frag);
        }
        insertAdjacentHTML(where,html) {
            let parent=this, before=null;
            switch (String(where).toLowerCase()) {
            case 'beforebegin': parent=this.parentNode; before=this; break;
            case 'afterbegin': before=this.firstChild; break;
            case 'beforeend': break;
            case 'afterend': parent=this.parentNode; before=this.nextSibling; break;
            default: throw new SyntaxError('position');
            }
            if (!parent) throw new Error('missing parent');
            const frag=(this.ownerDocument || doc).createDocumentFragment();
            parse(String(html),frag,false,!!frag.ownerDocument._inert);
            insert(parent,frag,before);
        }
        set innerHTML(v) {
            const d=this.nodeType===9 ? this : this.ownerDocument;
            const frag = d.createDocumentFragment();
            parse(String(v ?? ''), frag, false, !!d._inert);
            const target = this._tag === 'template' ? this.content : this;
            target._clear();
            insert(target, frag);
        }
        _clear() {
            if (doc._focused && doc._focused !== this && this.contains(doc._focused)) doc._focused = null;
            const old=observations && this._kids!==null ? Array.from(this.childNodes) : this._kids;
            if (Array.isArray(this._kids)) {
                const d=this.nodeType===9 ? this : this.ownerDocument;
                for (const child of this._kids) if (typeof child !== 'string') owned(child,d).parentNode = null;
            }
            this._kids = null;
            dirty = true;
            if (observations && old) mutation(this,'childList',null,old);
            if (definitions && Array.isArray(old)) for (const n of old) lifecycle(n);
        }
        cloneNode(deep=false,d=this.ownerDocument) {
            const copy = this.nodeType === 11 ? d.createDocumentFragment() : d.createElement(this._tag);
            if (this._ns !== undefined) copy._ns = this._ns;
            if (this._a) {
                copy._a = Object.assign(Object.create(null), this._a);
                for (const key in copy._a) if (key.startsWith('on')) inlineHandler(copy,key,copy._a[key]);
            }
            if (this._checked !== undefined) copy._checked = this._checked;
            if (this._value !== undefined) copy._value = this._value;
            if (deep) {
                if (this._content) copy._content = this._content.cloneNode(true,d);
                for (const child of childArray(this)) {
                    if (typeof child === 'string') push(copy,child);
                    else {
                        const node = child.cloneNode(true,d);
                        node.parentNode = copy;
                        push(copy,node);
                    }
                }
            }
            return copy;
        }
        appendChild(child) { return this.insertBefore(child,null); }
        insertBefore(child, ref) {
            if (!(child instanceof Node) || child.nodeType === 9) throw new TypeError('node');
            if (ref != null && ref.parentNode !== this) throw new Error('missing reference');
            if (child === ref) return child;
            for (let n=this; n; n=n.parentNode || n._host) if (n===child) throw new Error('cycle');
            if (child._host) throw new Error('shadow root');
            if (child.nodeType === 11) {
                insert(this, child, ref);
                return child;
            }
            child.remove();
            if (child._doc) delete child._doc;
            child.parentNode = this;
            if (ref == null) push(this, child);
            else this._kids.splice(this._kids.indexOf(ref), 0, child);
            dirty = true;
            if (observations) mutation(this,'childList',[child]);
            if (definitions) lifecycle(child);
            return child;
        }
        removeChild(child) {
            if (child.parentNode !== this) throw new Error('missing child');
            child.remove();
            return child;
        }
        replaceChild(child, old) {
            if (old.parentNode !== this) throw new Error('missing child');
            if (child !== old) { this.insertBefore(child, old); old.remove(); }
            return old;
        }
        replaceChildren(...args) {
            for (const n of args) if (n instanceof Node && n.contains(this)) throw new Error('cycle');
            this._clear();
            this.append(...args);
        }
        append(...args) {
            for (const v of args) {
                if (v instanceof Node) this.appendChild(v);
                else if (observations) this.appendChild(new Text(v));
                else push(this, escape(String(v)));
            }
            dirty = true;
        }
        prepend(...args) {
            const frag = new DocumentFragment();
            for (const n of args) if (n instanceof Node && n.contains(this)) throw new Error('cycle');
            frag.append(...args);
            this.insertBefore(frag, this.firstChild);
        }
        matches(s) { return predicate(s)(this); }
        closest(s) {
            const test = predicate(s);
            for (let n = this; n; n = n.parentElement) if (test(n)) return n;
            return null;
        }
        getElementsByTagName(tag) {
            tag = String(tag).toLowerCase();
            return query(this, n => tag === '*' || n._tag === tag, true);
        }
        getElementsByClassName(value) {
            const names = tokens(value);
            return names.length ? query(this, n => {
                return names.every(name => hasClass(n.className,name));
            }, true) : [];
        }
        querySelector(s) { return query(this, predicate(s)); }
        querySelectorAll(s) { return query(this, predicate(s), true); }
        focus() {
            if (!this.isConnected || this.disabled || doc._focused === this) return;
            doc._focused?.blur();
            doc._focused = this;
            if (textInput(this) && this.selectionStart == null) this.selectionStart = this.selectionEnd = 0;
            emit(this,'focus',false);
            if (doc._focused === this) emit(this,'focusin',true);
        }
        blur() {
            if (doc._focused !== this) return;
            doc._focused = null;
            emit(this,'blur',false);
            emit(this,'focusout',true);
        }
        click() { click(this); }
    }
    for (const type of ['click','dblclick','input','change','submit','keydown','keyup']) {
        const key='_'+type;
        Object.defineProperty(Element.prototype,'on'+type,{configurable:true,
            get() { return this[key] || null; },
            set(fn) { this[key]=typeof fn==='function' ? fn : null; dirty=true; }});
    }
    // Boolean attributes live on the HTML prototype. Reactive renderers
    // enumerate its setters to distinguish properties from string attributes.
    class HTMLElement extends Element {
        get hidden() { return this.hasAttribute('hidden'); }
        set hidden(v) { if (v) this.setAttribute('hidden',''); else this.removeAttribute('hidden'); }
        get form() {
            if (!listed(this)) return undefined;
            if (!this.hasAttribute('form')) return this.closest('form');
            const f=this.getRootNode().getElementById?.(this._a.form);
            return f?._tag==='form' ? f : null;
        }
    }
    // No permanent index, detached-node retention or per-mutation updates.
    // A saved collection resolves against the current tree on each access.
    function listed(n) { return /^(input|button|textarea|select|fieldset|output)$/.test(n._tag); }
    function submitButton(n) { return (n?._tag==='button' || n?._tag==='input') && n.type==='submit'; }
    function collection(items) {
        const methods={get length(){return items().length;}, item:i=>items()[i>>>0] ?? null,
            namedItem(k){ k=String(k); return k && items().find(n=>n.id===k || n.name===k) || null; },
            [Symbol.iterator](){return items()[Symbol.iterator]();}};
        return new Proxy(methods,{get(obj,k){
            if (typeof k!=='string' || k in obj) return obj[k];
            return /^(0|[1-9]\d*)$/.test(k) ? items()[k] : obj.namedItem(k) ?? undefined;
        }});
    }
    const submitEvent=elementClass('SubmitEvent',()=>class SubmitEvent extends Event {
        constructor(type,options={}) { super(type,options); this.submitter=options.submitter ?? null; }
    });
    const formClass=elementClass('HTMLFormElement',()=>class HTMLFormElement extends HTMLElement {
        get elements() {
            return this._elements ??= collection(()=>query(this.getRootNode(),n=>listed(n) && n.form===this,true));
        }
        get length() { return this.elements.length; }
        get method() { return this._a?.method?.toLowerCase() || 'get'; }
        set method(v) { this.setAttribute('method',v); }
        requestSubmit(button=null) {
            if (button!==null) {
                if (!submitButton(button)) throw new TypeError('Expected a submit button');
                if (button.form!==this) throw Object.assign(new Error('Wrong form'),{name:'NotFoundError'});
            }
            // DOM events only. Never give a page a way to navigate, collect
            // credentials or submit a hidden verification form through C.
            if (this._submitting || !this.isConnected || this.ownerDocument!==doc || this.closest('[hidden]')) return;
            this._submitting=true;
            try {
                if (!this.hasAttribute('novalidate') && !button?.hasAttribute('formnovalidate')) {
                    let valid=true;
                    for (const n of this.elements) {
                        if (!n.required || n.disabled || n.readOnly || n.closest('fieldset[disabled]')) continue;
                        if (n.type==='checkbox' ? !n.checked : n.type==='radio' ? !n.checked && !radioPeer(n) : textInput(n) && !n.value) {
                            dispatch(n,new Event('invalid',{cancelable:true})); valid=false;
                        }
                    }
                    if (!valid) return;
                }
                dispatch(this,new (submitEvent())('submit',{bubbles:true,cancelable:true,submitter:button}));
            } finally { this._submitting=false; }
        }
    });
    const frameClass=elementClass('HTMLIFrameElement',()=>class HTMLIFrameElement extends HTMLElement {
        constructor(attrs) { super('iframe',attrs); }
        get contentWindow() { return null; }
        get contentDocument() { return this._preview ?? null; }
    });
    const mediaClass=elementClass('HTMLMediaElement',()=>class HTMLMediaElement extends HTMLElement {
        get src() { return this.getAttribute('src') || ''; }
        set src(v) { this.setAttribute('src',v); }
    });
    const anchorClass=elementClass('HTMLAnchorElement',()=>class HTMLAnchorElement extends HTMLElement {
        get href() {
            const ref=this.getAttribute('href');
            if (ref===null) return '';
            try { return new URL(ref,doc.baseURI).href; } catch { return ref; }
        }
        set href(v) { this.setAttribute('href',v); }
    });
    const svgClass=elementClass('SVGElement',()=>class SVGElement extends Element {
        constructor(tag) { super(tag); this._ns='http://www.w3.org/2000/svg'; }
    });
    function makeElement(tag, attrs) {
        const node=tag==='a' ? new (anchorClass())(tag,attrs) : tag === 'iframe' ? new (frameClass())(attrs) : tag==='audio' || tag==='video' ?
            new (mediaClass())(tag,attrs) : tag==='form' ? new (formClass())(tag,attrs) : new HTMLElement(tag,attrs);
        if (definitions?.has(tag)) upgrade(node,definitions.get(tag));
        return node;
    }

    function insert(parent, frag, before = null) {
        const added=observations ? Array.from(frag.childNodes) : definitions && Array.isArray(frag._kids) ? frag._kids.slice() : null;
        if (Array.isArray(frag._kids)) {
            for (const child of frag._kids) if (typeof child !== 'string') child.parentNode = parent;
        }
        if (parent._kids === null) parent._kids = frag._kids;
        else if (frag._kids !== null) {
            const kids = childArray(parent), added = childArray(frag);
            if (!before) parent._kids = kids.concat(added);
            else {
                const at = kids.indexOf(before);
                parent._kids = kids.slice(0,at).concat(added, kids.slice(at));
            }
        }
        frag._kids = null;
        dirty = true;
        if (observations && added.length) {
            mutation(frag,'childList',null,added);
            mutation(parent,'childList',added);
        }
        if (definitions && added) for (const n of added) lifecycle(n);
    }
    class DocumentFragment extends Element {
        constructor() { super(''); }
        get nodeType() { return 11; }
        get nodeName() { return '#document-fragment'; }
        getElementById(id) { return Document.prototype.getElementById.call(this,id); }
    }
    const shadowClass=elementClass('ShadowRoot',()=>class ShadowRoot extends DocumentFragment {
        constructor(host,mode) { super(); this._host=host; this.mode=mode; }
        get host() { return this._host; }
    });
    function reaction(node,key,...args) {
        try { node[key]?.(...args); } catch {}
    }
    function attributeChanged(node,name,old,value) {
        if (!node._constructing && node._definition.observed?.has(name))
            reaction(node,'attributeChangedCallback',name,old,value,null);
    }
    function upgrade(node,def) {
        if (node._definition || node._failed || node.namespaceURI!==htmlNS) return;
        const previous=upgrading;
        node._definition=def; node._constructing=true; upgrading=node;
        try {
            Object.setPrototypeOf(node,def.ctor.prototype);
            if (new def.ctor()!==node) throw new Error('custom constructor');
        } catch {
            node._failed=true; node._definition=null;
            return;
        } finally { upgrading=previous; node._constructing=false; }
        if (def.observed && node._a) for (const k of Object.keys(node._a)) attributeChanged(node,k,null,node._a[k]);
    }
    function lifecycle(node) {
        if (!node || typeof node==='string' || node instanceof Text || (hasInertDocument && node.ownerDocument?._inert)) return;
        const def=definitions.get(node._tag);
        if (def && !node._definition) upgrade(node,def);
        if (node._definition && !node._constructing) {
            const live=node.isConnected;
            if (live!==!!node._connected) {
                node._connected=live;
                reaction(node,live?'connectedCallback':'disconnectedCallback');
            }
        }
        if (node._shadow) lifecycle(node._shadow);
        if (node._tag!=='template' && Array.isArray(node._kids)) for (const n of node._kids.slice()) lifecycle(n);
    }
    function validName(name) { return /^[a-z][a-z0-9._-]*-[a-z0-9._-]*$/.test(name); }
    lazy('customElements',()=>({
        define(name,ctor,options) {
            if (!validName(name) || options?.extends || !(ctor.prototype instanceof Element) ||
                definitions?.has(name) || constructors?.has(ctor)) throw new TypeError('custom element');
            const observed=ctor.prototype.attributeChangedCallback ? new Set(ctor.observedAttributes) : null;
            const def={name,ctor,observed};
            (definitions ??= new MapType()).set(name,def);
            (constructors ??= new MapType()).set(ctor,def);
            lifecycle(doc);
            waiting?.get(name)?.resolve(ctor); waiting?.delete(name);
        },
        get(name) { return definitions?.get(name)?.ctor; },
        upgrade(root) { if (definitions) lifecycle(root); },
        whenDefined(name) {
            if (!validName(name)) return Promise.reject(new TypeError('custom element'));
            if (definitions?.has(name)) return Promise.resolve(definitions.get(name).ctor);
            if (!waiting?.has(name)) {
                let resolve;
                const promise=new Promise(r=>{ resolve=r; });
                (waiting ??= new MapType()).set(name,{promise,resolve});
            }
            return waiting.get(name).promise;
        }
    }));
    // TreeWalker is live: templates may insert or remove nodes between steps.
    // Keep text runs compact when the walker only wants elements or comments.
    function walkChild(parent, after, mask) {
        if (mask & 4) return after ? after.nextSibling : parent.firstChild;
        const kids=parent._kids;
        if (!Array.isArray(kids)) return null;
        const start=after ? kids.indexOf(after)+1 : 0;
        if (after && !start) return null;
        for (let i=start; i<kids.length; i++) if (typeof kids[i]!=='string') return kids[i];
        return null;
    }
    lazy('NodeFilter',()=>({SHOW_ALL:0xffffffff,SHOW_ELEMENT:1,SHOW_TEXT:4,SHOW_COMMENT:128,
        FILTER_ACCEPT:1,FILTER_REJECT:2,FILTER_SKIP:3}));
    lazy('TreeWalker',()=>class TreeWalker {
        constructor(root,mask,filter) {
            if (!(root instanceof Node)) throw new TypeError('root');
            this.root=this.currentNode=root; this.whatToShow=mask>>>0; this.filter=filter;
        }
        nextNode() {
            let n=this.currentNode, skip=false;
            for (;;) {
                let next=!skip && walkChild(n,null,this.whatToShow);
                while (!next) {
                    if (n===this.root || !n.parentNode) return null;
                    next=walkChild(n.parentNode,n,this.whatToShow);
                    n=n.parentNode;
                }
                n=next;
                skip=false;
                if (!(this.whatToShow & (1<<(n.nodeType-1)))) continue;
                const f=this.filter, result=!f ? 1 : typeof f==='function' ? f(n) : f.acceptNode(n);
                if (result===1) return this.currentNode=n;
                skip=result===2;
            }
        }
    });
    class Document extends Element {
        get forms() { return this._forms ??= collection(()=>query(this,n=>n._tag==='form',true)); }
        get nodeType() { return 9; }
        get nodeName() { return '#document'; }
        get defaultView() { return this===doc ? win : null; }
        get implementation() { return this._impl ??= {createHTMLDocument:detachedDocument}; }
        get contentType() { return 'text/html'; }
        get activeElement() { return this._focused || this.body; }
        createDocumentFragment() { return owned(new DocumentFragment(),this); }
        createTextNode(value) { return owned(new Text(value),this); }
        createComment(value) { return owned(new Comment(value),this); }
        createTreeWalker(root,mask=0xffffffff,filter=null) { return new TreeWalker(root,mask,filter); }
        importNode(node, deep) { return node.cloneNode(deep,this); }
        createElementNS(ns,tag) {
            if (ns==='http://www.w3.org/2000/svg' && /^[a-z][\w:-]*$/i.test(tag)) return owned(new (svgClass())(String(tag)),this);
            const element = this.createElement(tag);
            if (ns !== htmlNS) element._ns = ns || null;
            return element;
        }
        getElementById(id) { id = String(id); return id ? query(this, n => n._a?.id === id) : null; }
        getElementsByName(name) { name=String(name); return query(this,n=>n._a?.name===name,true); }
        createElement(tag) {
            tag = String(tag).toLowerCase();
            if (!/^[a-z][\w:-]*$/.test(tag)) throw new Error('tag name');
            return this._inert ? owned(new HTMLElement(tag),this) : makeElement(tag);
        }
        get title() { return this.querySelector('title')?.textContent || ''; }
        set title(v) {
            let title = this.querySelector('title');
            if (!title) title = this.head.appendChild(new Element('title'));
            title.textContent = String(v);
        }
        write(...args) {
            const frag = this.createDocumentFragment();
            parse(args.join(''), frag, false,!!this._inert);
            const p = this===doc && cursor?.parentNode;
            if (p && p !== this.head) insert(p, frag, cursor);
            else insert(this.body, frag);
        }
        writeln(...args) { this.write(...args, '\n'); }
    }

    function detachedDocument(title) {
        hasInertDocument=true;
        const d=new Document('');
        d._inert=true;
        d.documentElement=d.appendChild(new HTMLElement('html'));
        d.head=d.documentElement.appendChild(new HTMLElement('head'));
        d.body=d.documentElement.appendChild(new HTMLElement('body'));
        if (title!==undefined) d.title=title;
        d.readyState='complete';
        return d;
    }

    function parseDetached(html) {
        const d=detachedDocument(), root=d.createDocumentFragment();
        parse(html,root,false,true);
        const body=root.querySelector('body'), head=root.querySelector('head');
        if (head) { d.documentElement.replaceChild(head,d.head); d.head=head; }
        if (body) { d.documentElement.replaceChild(body,d.body); d.body=body; }
        else insert(d.body,root);
        return d;
    }
    lazy('DOMParser',()=>class DOMParser {
        parseFromString(input,type) {
            if (type!=='text/html') throw new TypeError('HTML only');
            const html=String(input);
            if (html.length>65536) throw new RangeError('Document limit');
            return parseDetached(html);
        }
    });
    // Support a scriptless preview written by its parent. Reuse the same
    // credential-free queue, redirects and page quotas as data requests.
    async function loadPreview(frame) {
        const src=frame.getAttribute('src');
        const eligible=()=>frame.isConnected && frame.getAttribute('src')===src &&
            !frame.hasAttribute('srcdoc') && frame.getAttribute('sandbox')?.trim()==='allow-same-origin';
        if (!src || !eligible() || !address) return;
        try {
            const response=await fetch(src,{credentials:'omit'});
            if (!response.ok || !/^text\/html(?:\s*;|$)/i.test(response.headers.get('content-type'))) return;
            const html=await response.text();
            if (!eligible() || html.length>65536) return;
            const d=parseDetached(html);
            d.URL=d.documentURI=d.baseURI=response.url;
            frame._preview=d;
            dirty=true;
            emit(frame,'load',false);
        } catch { /* An unavailable frame stays empty. */ }
    }

    // Consume an entire raw-text element before resuming tokenization. Only
    // the original parse contributes script sources; innerHTML is inert.
    function parse(html, root, original, inert=false) {
        const stack = [root], tag = /<(\/?)([a-z][\w:-]*)(?=[\s/>])/iy;
        const attr = /\s*([^\s"'<>/=]+)(?:\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s"'<>`]*)))?/y;
        const end = /\s*(\/?)>/y;
        let p = 0;
        while (p < html.length) {
            const parent = stack.at(-1), lt = html.indexOf('<',p);
            if (lt < 0) { push(parent, own(html.slice(p))); break; }
            if (lt > p) push(parent, own(html.slice(p,lt)));
            if (html.startsWith('<!--',lt)) {
                const i = html.indexOf('-->',lt+4);
                if (i < 0) break;
                // Framework templates use comments as insertion anchors. Keep
                // them in fragments, without paying per-comment on static HTML.
                if (!original) {
                    const marker=new Comment(own(html.slice(lt+4,i)));
                    marker.parentNode=parent; push(parent,marker);
                }
                p = i+3; continue;
            }
            if (html[lt+1] === '!' || html[lt+1] === '?') {
                const i = html.indexOf('>',lt+2);
                if (i < 0) break;
                if (!original && !/^<!doctype\b/i.test(html.slice(lt,lt+10))) {
                    const marker=new Comment(own(html.slice(lt+(html[lt+1]==='!'?2:1),i)));
                    marker.parentNode=parent; push(parent,marker);
                }
                p = i+1; continue;
            }
            tag.lastIndex = lt;
            const t = tag.exec(html);
            if (!t) { push(parent, '&lt;'); p = lt+1; continue; }
            const name = t[2].toLowerCase();
            p = tag.lastIndex;
            let close, attrs = null;
            for (;;) {
                end.lastIndex = p;
                close = end.exec(html);
                if (close) { p = end.lastIndex; break; }
                attr.lastIndex = p;
                const a = attr.exec(html);
                if (!a) throw new Error('malformed tag');
                if (!t[1]) {
                    (attrs ??= Object.create(null))[a[1].toLowerCase()] ??= own(decode(a[2] ?? a[3] ?? a[4] ?? ''));
                }
                p = attr.lastIndex;
            }
            if (t[1]) {
                for (let i = stack.length-1; i > 0; i--) {
                    if (stack[i]._tag === name) { stack.length = i; break; }
                }
                continue;
            }
            const node = inert ? new HTMLElement(name,attrs) : makeElement(name, attrs);
            if (original && name==='iframe' && attrs?.sandbox?.trim()==='allow-same-origin' && attrs.src &&
                !('srcdoc' in attrs) && (frames?.length ?? 0)<2 &&
                !stack.some(n=>n._tag==='template')) (frames ??= []).push(node);
            if (original && name === 'template' && attrs?.shadowrootmode) node._declarative = true;
            node.parentNode = parent;
            push(parent, node);
            if (attrs && !inert) {
                for (const k in attrs) if (k.startsWith('on') && (k!=='onload' || name==='body' || name==='iframe'))
                    inlineHandler(node,k,attrs[k]);
            }
            if (raw.test(name)) {
                const re = new RegExp('</'+name+'(?=[\\s/>])[^>]*>', 'ig');
                re.lastIndex = p;
                const match = re.exec(html), start = p, stop = match ? match.index : html.length;
                p = match ? re.lastIndex : html.length;
                if (name === 'script') {
                    // Keep inert data blocks readable by application scripts.
                    // Never turn them into scripts or emit them as visible HTML.
                    if (attrs?.type && /^(?:application|text)\/(?:[\w.-]+\+)?json(?:\s*;|$)/i.test(attrs.type.trim()))
                        node._kids = escape(own(html.slice(start,stop)));
                    if (original && match && scripts.length < 128 && !stack.some(n => n._tag === 'template')) {
                        const type = (attrs?.type || '').trim(), module = /^module$/i.test(type);
                        const src = attrs && 'src' in attrs;
                        if (src) ++srcSlot;
                        if (attrs?.integrity || (!module && (attrs?.nomodule !== undefined ||
                            (type && !/^(text|application)\/(java|ecma)script\s*(?:;|$)/i.test(type))))) continue;
                        const code = src ? (files ? files[srcSlot] : external) :
                            start===stop && start===files?.inlineAt ? 1 : own(html.slice(start,stop));
                        if (src) external = null;
                        if (code && /\S/.test(code)) scripts.push({node,code,module,slot:src ? srcSlot : 0,
                            deferred:module || !!(src && 'defer' in attrs)});
                    }
                } else if (name === 'style') node._kids = own(html.slice(start,stop));
                else if (name === 'title' || name === 'textarea') node._kids = own(html.slice(start,stop)).replaceAll('<','&lt;');
            } else if (!empty.test(name) && !close[1]) {
                if (stack.length >= 128) throw new RangeError('tree depth');
                stack.push(node);
            }
        }
    }

    const control = n => n._tag === 'button' || n._tag === 'input' || n._tag==='textarea';
    function routed(node, local) {
        return node._a?.href?.startsWith('#') && !node.hasAttribute('target') &&
            (handles(win,'hashchange') || handles(win,'popstate')) && (local ?? !doc.querySelector('base[href]'));
    }
    function clickTarget(node, checkbox, local) {
        if (disabledControl(node)) return false;
        if (submitButton(node) && node.form && handles(node.form,'submit') && node.form.method==='get' &&
            query(node.form,n=>n._tag==='input' && textInput(n) && editable(n))) return true;
        if (node._tag==='a' && routed(node,local)) return true;
        if (handles(node,'dblclick') && !query(node,control)) return true;
        if (node._tag==='label' && !node.htmlFor && !query(node,control)) {
            for (let p=node.parentNode;p;p=p.parentNode) if (handles(p,'dblclick')) return true;
        }
        // Native links are inherited by descendant text. A delegating container
        // must not claim its controls' clicks before they reach the actual target.
        // A delegated no-op link can activate its listeners. Never evaluate
        // a javascript: URL or turn it into a transport request.
        const delegated=node._tag==='a' && (/^javascript:\s*void\(0\);?$/i.test(node._a?.href) ||
            node._a?.href==='#' || (node._a?.role==='tab' && node._a.href?.startsWith('#')));
        if (!checkbox && node._tag !== 'button' && !delegated) {
            return handles(node,'click') && (node._tag === 'a' || !query(node,control));
        }
        for (let obj=node; obj; obj=obj===doc ? win : obj.parentNode) {
            if (!checkbox && obj._tag === 'form') return false;
            if (handles(obj,'click') || (checkbox && (handles(obj,'input') || handles(obj,'change')))) return true;
            if (obj===win) break;
        }
        return false;
    }
    function textInput(node) {
        return node?._tag==='textarea' || (node?._tag === 'input' && (node.type === 'text' || node.type === 'search'));
    }
    function setTextValue(node, value) {
        node._value = node._tag==='textarea' ? value.replace(/\r\n?/g,'\n') : value;
        node.selectionStart = node.selectionEnd = node._value.length;
        dirty = true;
    }
    // Only take over a GET search field if the page directly handles edits
    // and has installed a submit listener. Never expose sign-in controls.
    function editable(node) {
        if (!textInput(node) || node.disabled || node.readOnly || node.hasAttribute('form')) return false;
        let listens = false;
        for (let obj=node; obj; obj=obj===doc ? win : obj.parentNode) {
            if (obj._tag === 'fieldset' && obj.disabled) return false;
            if (obj._tag==='form' && (node._tag!=='input' || !node.name ||
                !handles(obj,'submit') || !/^get$/i.test(obj._a?.method || 'get') ||
                query(obj,n=>n._tag==='input' && n.type==='password'))) return false;
            if (handles(obj,'input') || handles(obj,'change') || handles(obj,'keydown') || handles(obj,'keyup') ||
                (obj._tag==='form' && handles(obj,'submit'))) listens = true;
            if (obj===win) break;
        }
        return listens && node.isConnected;
    }
    function commit(node, value) {
        if (!editable(node)) return;
        if (node._tag==='textarea') value=value.replace(/\r\n?/g,'\n');
        node.focus();
        if (!editable(node)) return;
        if (node.value !== value) {
            setTextValue(node,value);
            emit(node,'input',true);
            emit(node,'change',true);
            if (node._tag==='textarea' && node.isConnected && !node.disabled)
                emit(node,'keyup',true,{key:'Unidentified',code:'',keyCode:0,which:0});
        }
        // Enter can submit the current value even when it hasn't changed.
        if (node._tag==='textarea') return;
        if (node.isConnected && !node.disabled && emit(node,'keydown',true) && editable(node)) {
            const form=node.form;
            if (form && handles(form,'submit')) {
                const button=query(form,submitButton);
                if (!button) form.requestSubmit();
                else if (!button.disabled && !button.closest('fieldset[disabled]')) click(button);
            }
        }
        if (node.isConnected && !node.disabled) emit(node,'keyup',true);
    }
    // Project text and formatting only. Never export attributes, form
    // controls, CSS, active links or nested requests from a child document.
    function writePreview(parent,put) {
        for (const n of childArray(parent)) {
            if (typeof n==='string') { put(escape(decode(n))); continue; }
            if (n.nodeType===3) { put(escape(n.data)); continue; }
            const tag=n._tag;
            if (n.nodeType!==1 || n.hidden || /^(head|title|style|script|noscript|template|iframe|svg|object|textarea|select)$/.test(tag)) continue;
            const keep=/^(p|h[1-6]|pre|code|strong|b|i|em|div|br|hr|ul|ol|li|blockquote|del|s|sub|sup|table|tr|td|th)$/.test(tag);
            if (keep) put('<'+tag+'>');
            writePreview(n,put);
            if (keep && !empty.test(tag)) put('</'+tag+'>');
        }
    }
    function writeChildren(parent, render, put, local, styles) {
        const kids = parent._kids;
        if (kids === null) return;
        if (typeof kids === 'string') { put(kids); return; }
        for (const n of kids) {
            if (typeof n === 'string') { put(n); continue; }
            if (n.nodeType === 3) { put(escape(n.data)); continue; }
            if (n.nodeType === 8) continue;
            const tag = n._tag;
            if (tag === 'iframe') {
                if (render && n.contentDocument) writePreview(n.contentDocument.body,put);
                continue;
            }
            if (tag === 'script' || tag === 'noscript' || (styles && tag==='svg')) continue;
            // Identical text-only sheets share one source within a live host.
            // IDs are local to this snapshot and cannot reference external CSS.
            if (styles && tag==='style' && !n._a && typeof n._kids==='string' && n._kids.length>=256) {
                let index=styles.get(n._kids);
                if (index) { put('<style data-brisa-css="'+index+'"></style>'); continue; }
                if (styles.size<32) {
                    index=styles.size+1; styles.set(n._kids,index);
                    put('<style data-brisa-css="'+index+'">'); put(n._kids); put('</style>'); continue;
                }
            }
            // Declarative roots belong to the original HTML parser. A template
            // created with innerHTML cannot introduce one on a later repaint.
            if (render && tag === 'template' && !n._declarative) continue;
            const checkbox = render && tag === 'input' && (n.type === 'checkbox' || n.type==='radio');
            const active = render && clickTarget(n,checkbox,local);
            const liveValue = render && tag === 'input' && n._value !== undefined;
            put('<'+tag);
            const attrs = n._a;
            if (attrs) for (const k in attrs) {
                if (k === 'data-brisa-click' || k === 'data-brisa-input' || k === 'data-brisa-root' || k==='data-brisa-box' || k==='data-brisa-css' || (render && k.startsWith('on'))) continue;
                if (checkbox && k === 'checked' && !n.checked) continue;
                if (liveValue && k === 'value') continue;
                if (active && tag === 'a' && k === 'href') continue;
                put(' '+k+'="'+escape(attrs[k]).replaceAll('"','&quot;')+'"');
            }
            // Reflect live checkedness in the native snapshot, leaving innerHTML's default intact.
            if (checkbox && n.checked && !n.hasAttribute('checked')) put(' checked=""');
            if (liveValue) put(' value="'+escape(n._value).replaceAll('"','&quot;')+'"');
            if (render && (tag==='input' || tag==='textarea') && editable(n)) {
                (targets ??= new MapType()).set(n._serial,n);
                put(' data-brisa-input="'+n._serial+'"');
            }
            if (active) {
                const id = !n.getRootNode()._host && /^[\w-]{1,96}$/.test(n.id) ? n.id : 'brisa-'+n._serial;
                (targets ??= new MapType()).set(id,n);
                if (n.id && !n.getRootNode()._host) targets.set(n.id,n);
                put(' data-brisa-click="'+id+'"');
            }
            if (render && n._shadow) put(' data-brisa-root="live"');
            // Prime directly clickable elements for synchronous geometry in a
            // later click handler. Delegated events must not measure whole trees.
            if (render && (n._measure || (active && n._events?.click && primed<32))) {
                if (!n._measure) primed++;
                put(' data-brisa-box="'+n._serial+'"');
            }
            put('>');
            if (render && n._shadow && !empty.test(tag)) {
                // Reuse the native slot and scoped-style compositor. Keep
                // shadow children out of light DOM queries and innerHTML.
                put(n._shadow.mode==='open' ? '<template shadowrootmode="open">' : '<template shadowrootmode="closed">');
                writeChildren(n._shadow,true,put,local,styles || new MapType());
                put('</template>');
            }
            if (render && tag==='textarea') put(escape(n.value)+'</textarea>');
            else if (!empty.test(tag)) { writeChildren(n._content || n, render, put, local, styles); put('</'+tag+'>'); }
        }
    }
    let primed=0;
    function serialize(root, render) {
        if (render) primed=0;
        // Bound the number of temporary tag and attribute strings alive at once.
        const parts = [], chunks = [];
        let size = 0;
        function put(s) {
            if ((size += s.length) > 1048576) throw new RangeError('output limit');
            parts.push(s);
            if (parts.length === 128) { chunks.push(parts.join('')); parts.length = 0; }
        }
        // One base lookup per routed frame. Long discussion threads can
        // have hundreds of fragment links pointing to other comments.
        const local=!!(render && (handles(win,'hashchange') || handles(win,'popstate')) && !doc.querySelector('base[href]'));
        writeChildren(root, render, put, local);
        if (!chunks.length) return parts.join('');
        if (parts.length) chunks.push(parts.join(''));
        return chunks.join('');
    }

    const doc = new Document('');
    parse(source.includes('\0') ? source.replaceAll('\0','\ufffd') : source, doc, true);
    if (external) scripts.push({node:null, code:external});
    source = external = files = null;
    if (!scripts.length && !hasHandler) return null;
    // Stable sort: keep document order within each group. The worker has
    // already finished all I/O, so there is no background script fetch.
    if (scripts.length>1) scripts.sort((a,b) => Number(!!a.deferred)-Number(!!b.deferred));
    doc.documentElement = doc.querySelector('html') || doc;
    doc.head = doc.querySelector('head');
    if (!doc.head) {
        doc.head = new HTMLElement('head');
        doc.head.parentNode = doc.documentElement;
        const kids = childArray(doc.documentElement);
        kids.unshift(doc.head);
        doc.documentElement._kids = kids;
    }
    doc.body = doc.querySelector('body');
    if (!doc.body) {
        doc.body = new HTMLElement('body');
        for (const n of childArray(doc.documentElement)) {
            if (n === doc.head) continue;
            const parent = n._tag === 'title' ? doc.head : doc.body;
            if (typeof n !== 'string') n.parentNode = parent;
            push(parent, n);
        }
        doc.documentElement._kids = [doc.head];
        doc.documentElement.appendChild(doc.body);
    }
    doc.readyState = 'loading';
    function schedule(fn, ms, args, repeat) {
        if (typeof fn !== 'function' || timers?.size >= 32 || callbacks >= 256) return 0;
        const delay = Math.min(60000, Math.max(0, Number(ms) || 0));
        (timers ??= new MapType()).set(++timerId, {fn, args, due:now+delay, interval:repeat ? Math.max(16,delay) : 0});
        return timerId;
    }
    function cancel(id) {
        if (!timers?.delete(id)) return false;
        if (!timers.size) timers = null;
        return true;
    }
    const noop = () => {};
    // The VM sees the final document address. Assignments cannot navigate or
    // reach the transport. Relative resources still resolve in the C loader.
    const href = address || 'about:blank';
    const parts = /^(https?:)\/\/(\[[^\]]+\]|[^:/?#]+)(:\d+)?([^?#]*)(\?[^#]*)?(#.*)?$/i.exec(href);
    const [,protocol,hostname,port='',path='',search='',hash=''] = parts || ['', 'about:', '', '', 'blank'];
    const host = hostname+port;
    let fragment=hash;
    function changeHash(hash) {
        const next=hash ? '#'+String(hash).replace(/^#/,'').replaceAll(' ','%20') : '';
        if (fragment===next || next.length>4096) return;
        const oldURL=location.href;
        history.pushState(null,'',href.split('#')[0]+next);
        const newURL=location.href;
        emit(win,'popstate',false,{state:null});
        emit(win,'hashchange',false,{oldURL,newURL});
    }
    const location = Object.freeze({get href() { return href.split('#')[0]+fragment; },protocol,host,hostname,port:port.slice(1),pathname:path || '/',
        search,get hash() { return fragment; },set hash(v) { changeHash(v); },origin:host ? protocol+'//'+host : 'null',toString() { return this.href; }});
    doc.location = location;
    doc.URL = doc.documentURI = href;
    // A document-local router may update its fragment. No host navigation.
    let state = null, entries=1;
    const history = {
        get length() { return entries; },
        get state() { return state; },
        pushState(value,title,url) { this.replaceState(value,title,url); entries++; },
        replaceState(value, title, url) {
            if (url != null && url !== '') {
                const next=String(url), base=href.split('#')[0];
                if (next.length>4096 || (!next.startsWith('#') && next.split('#')[0]!==base)) throw new Error('navigation unavailable');
                fragment=next.slice(next.indexOf('#')<0 ? next.length : next.indexOf('#'));
                doc.URL=doc.documentURI=location.href;
            }
            state = value;
        }
    };
    const start = now;
    // A cheap inline view for scripts testing visibility. Author stylesheets
    // and final font/layout metrics live in the native renderer.
    function getComputedStyle(node) {
        if (!(node instanceof Element)) throw new TypeError('element');
        const getPropertyValue = key => getStyle(node,key) || (key==='display' ?
            (node.hidden ? 'none' : /^(html|body|div|p|main|section|aside|header|footer|nav|h[1-6]|form|ul|ol|article|pre)$/.test(node._tag) ? 'block' : 'inline') :
            key==='visibility' ? 'visible' : key==='opacity' ? '1' : '');
        return new Proxy({getPropertyValue},{get:(obj,k)=>k in obj ? obj[k] : getPropertyValue(k)});
    }
    // The UI supplies CSS-pixel rectangles from the last completed layout.
    // No per-element layout objects and no timer polling when the view is idle.
    let boxes, intersections, mediaLists, dark=false, pendingY=-1;
    function scrollTo(x,y) {
        if (x && typeof x==='object') y=x.top;
        if (y===undefined) return;
        // Coalesce requests until the native layout is ready. The host also
        // clamps to the actual scroll range after scaling for DPI and zoom.
        y=Number(y);
        pendingY=Number.isFinite(y) ? Math.max(0,Math.min(0x3ffffff,Math.round(y))) : 0;
    }
    function rect(left=0,top=0,right=0,bottom=0) {
        return {x:left,y:top,left,top,right,bottom,width:right-left,height:bottom-top};
    }
    function bounds(node) {
        if (boxes) for (let i=1;i<boxes.length;i+=5) if (boxes[i]===node._serial)
            return rect(boxes[i+1],boxes[i+2]-win.scrollY,boxes[i+3],boxes[i+4]-win.scrollY);
        return rect();
    }
    lazy('IntersectionObserver',()=>class IntersectionObserver {
        constructor(callback,{root=null,threshold=0}={}) {
            if (root || typeof callback!=='function') throw new TypeError('Viewport only');
            this.root=null; this.fn=callback; this.items=new MapType();
            this.thresholds=[].concat(threshold).map(Number).sort((a,b)=>a-b);
            if (this.thresholds.some(t=>!(t>=0 && t<=1))) throw new RangeError('threshold');
        }
        observe(n) {
            if (!(n instanceof Element)) throw new TypeError('element');
            if (this.items.has(n)) return;
            if (this.items.size>=128) throw new RangeError('observation limit');
            (intersections ??= new Set()).add(this);
            this.items.set(n,null); n._measure=true; dirty=true;
        }
        unobserve(n) { this.items.delete(n); if (!this.items.size) this.disconnect(); }
        disconnect() { this.items.clear(); intersections?.delete(this); }
        takeRecords() { return []; }
    });
    function intersectionsForView(width,height) {
        for (const ob of [...intersections]) {
            const entries=[];
            for (const [target,previous] of ob.items) {
                const b=bounds(target), l=Math.max(0,b.left), t=Math.max(0,b.top);
                const r=Math.min(width,b.right), bottom=Math.min(height,b.bottom);
                const seen=r>l && bottom>t;
                const ratio=seen ? (r-l)*(bottom-t)/(b.width*b.height) : 0;
                const level=seen ? ob.thresholds.filter(v=>v<=ratio).length : -1;
                if (level===previous) continue;
                ob.items.set(target,level);
                entries.push({target,time:now-start,isIntersecting:seen,intersectionRatio:ratio,
                    boundingClientRect:b,intersectionRect:seen?rect(l,t,r,bottom):rect(),rootBounds:rect(0,0,width,height)});
            }
            if (entries.length) try { ob.fn(entries,ob); } catch {}
        }
    }
    function mediaTest(media) {
        return media.toLowerCase().split(',').some(group=>group.trim().split(/\s+and\s+/).every(q=>{
            if (/^(all|screen|\(forced-colors:\s*none\))$/.test(q)) return true;
            const color=/^\(prefers-color-scheme:\s*(dark|light)\)$/.exec(q);
            if (color) return dark===(color[1]==='dark');
            const size=/^\((min-|max-)?width:\s*(\d+)px\)$/.exec(q);
            if (!size) return false;
            const w=win.innerWidth;
            return size[1]==='min-' ? w>=+size[2] : size[1]==='max-' ? w<=+size[2] : w===+size[2];
        }));
    }
    function matchMedia(query) {
        const media=String(query), list=new EventTarget();
        Object.assign(list,{media,addListener(fn){this.addEventListener('change',fn);},
            removeListener(fn){this.removeEventListener('change',fn);}});
        Object.defineProperty(list,'matches',{get:()=>mediaTest(media)});
        if ((mediaLists?.size ?? 0)<64) (mediaLists ??= new MapType()).set(list,list.matches);
        return list;
    }
    function scrollView(y,height,extent,width,view,scroll) {
        win.innerHeight=height; win.innerWidth=width;
        win.scrollY=win.pageYOffset=y;
        win.scrollX=win.pageXOffset=0;
        const root=doc.documentElement;
        doc.scrollingElement=root;
        root.clientHeight=height; root.clientWidth=width; root.scrollTop=y; root.clientTop=0;
        root.scrollHeight=root.offsetHeight=doc.body.scrollHeight=doc.body.offsetHeight=extent;
        if (view) {
            boxes=new Int32Array(view); dark=!!boxes[0];
            if (mediaLists) for (const [list,old] of mediaLists) if (old!==list.matches) {
                mediaLists.set(list,list.matches);
                emit(list,'change',false,{media:list.media,matches:list.matches});
            }
            if (intersections?.size) intersectionsForView(width,height);
        }
        if (scroll) emit(doc,'scroll',true);
    }
    Object.assign(win, {
        navigator:Object.freeze({userAgent:'Brisa/2.1 (Windows NT 10.0; Win64; x64)',language:'en-US'}),
        getComputedStyle, matchMedia, scrollTo, scroll:scrollTo, scrollY:0, pageYOffset:0,
        window:win, self:win, document:doc, Node, NodeList, Text, Comment, Document, DocumentFragment,
        Element, HTMLElement, location, history, origin:location.origin,
        EventTarget, Event, CustomEvent,
        dispatchEvent:e=>EventTarget.prototype.dispatchEvent.call(win,e),
        console:{log:noop, info:noop, warn:noop, debug:noop, error:noop},
        addEventListener:(t,f,o) => listen(win,t,f,o), removeEventListener:(t,f,o) => listen(win,t,f,o,true),
        setTimeout:(fn,ms,...args) => schedule(fn,ms,args,false),
        setInterval:(fn,ms,...args) => schedule(fn,ms,args,true),
        clearTimeout:cancel, clearInterval:cancel,
        requestAnimationFrame:fn => schedule(() => fn(now-start),16,[],false), cancelAnimationFrame:cancel,
        queueMicrotask:fn => Promise.resolve().then(fn)
    });
    function loaded() {
        doc.readyState='complete';
        emit(doc.body,'load',false);
        emit(win,'load',false);
    }
    // The dispatcher is held by C only. The page has no host object to call.
    return (op, id, time, value, extent, width, view) => {
        now = time;
        switch (op) {
        case 'next': {
            const script = scripts?.[nextScript];
            if (script) scripts[nextScript++] = null;
            if (!script || nextScript === scripts.length) scripts = null;
            cursor = script?.node;
            moduleTurn = !!script?.module;
            moduleSlot = script?.slot || 0;
            doc.currentScript = moduleTurn ? null : cursor || null;
            if (script?.deferred) doc.readyState = 'interactive';
            return script?.code ?? null;
        }
        case 'module': return moduleTurn;
        case 'scroll': case 'view': scrollView(id,value,extent,width,view,op==='scroll'); break;
        case 'takeScroll': { const y=pendingY; pendingY=-1; return y; }
        case 'observesScroll': return !!(handles(doc,'scroll') || handles(win,'scroll') || intersections?.size || mediaLists || boxes?.length>1);
        case 'slot': return moduleSlot;
        case 'ready':
            cursor = null;
            doc.currentScript = null;
            scripts = null;
            doc.readyState = 'interactive';
            emit(doc,'DOMContentLoaded',true);
            if (frames) {
                Promise.all(frames.map(loadPreview)).then(loaded,loaded);
                frames=null;
            } else loaded();
            break;
        case 'click': case 'dblclick': {
            const target=targets?.get(id);
            if (target) {
                click(target);
                if (op==='dblclick' && target.isConnected && !disabledControl(target)) emit(target,'dblclick',true);
            }
            break;
        }
        case 'input': commit(targets?.get(Number(id)),value); break;
        case 'tick': {
            if (!timers) break;
            // Map preserves insertion order. New callbacks wait for the next
            // turn without keeping a snapshot of cancelled callbacks alive.
            const last = timerId;
            let count = 0;
            for (const [key,t] of timers) {
                if (key > last) break;
                if (t.due > now) continue;
                if (t.interval) t.due = now+t.interval; else timers.delete(key);
                callbacks++;
                try { t.fn.apply(win,t.args); } catch {}
                if (callbacks >= 256) { timers = null; break; }
                if (++count >= 8) break;
            }
            if (!timers?.size) timers = null;
            break;
        }
        case 'due': {
            // -1 waits on an external event without arming a polling timer.
            if (!timers) {
                if (targets?.size || dirty || handles(doc,'scroll') || handles(win,'scroll') || intersections?.size) return -1;
                if (mediaLists) for (const list of mediaLists.keys()) if (handles(list,'change')) return -1;
                return null;
            }
            let due = -1;
            for (const t of timers.values()) if (due < 0 || t.due < due) due = t.due;
            return due;
        }
        case 'render':
            if (!dirty) return null;
            dirty = false;
            targets = null;
            return serialize(doc, true);
        }
    };
})
