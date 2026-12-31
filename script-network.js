// Trusted lazy factory. The loader checks origin again on every hop.
(function network(address,PromiseType,enqueue) {
    'use strict';
    let count=0;
    function decodePart(s) {
        s = s.replaceAll('+',' ');
        try { return decodeURIComponent(s); } catch { return s; }
    }
    function encodePart(s) {
        return encodeURIComponent(s).replaceAll('%20','+').replace(/[!'()~]/g,
            c => '%'+c.charCodeAt(0).toString(16).toUpperCase());
    }
    class URLSearchParams {
        constructor(input='') {
            this._pairs = [];
            if (typeof input === 'string') {
                for (const item of input.replace(/^\?/,'').split('&')) {
                    if (!item) continue;
                    const i = item.indexOf('=');
                    this.append(decodePart(i<0 ? item : item.slice(0,i)),i<0 ? '' : decodePart(item.slice(i+1)));
                }
            } else if (input != null) {
                for (const [k,v] of input[Symbol.iterator] ? input : Object.entries(input)) this.append(k,v);
            }
        }
        get size() { return this._pairs.length; }
        append(k,v) { this._pairs.push([String(k),String(v)]); this._change?.(); }
        get(k) { k=String(k); return this._pairs.find(p => p[0] === k)?.[1] ?? null; }
        getAll(k) { k=String(k); return this._pairs.filter(p => p[0] === k).map(p => p[1]); }
        has(k) { return this.get(k) !== null; }
        delete(k) { k=String(k); this._pairs=this._pairs.filter(p => p[0] !== k); this._change?.(); }
        set(k,v) {
            k=String(k);
            const pair=this._pairs.find(p => p[0] === k);
            if (!pair) return this.append(k,v);
            pair[1]=String(v);
            this._pairs=this._pairs.filter(p => p===pair || p[0]!==k);
            this._change?.();
        }
        *entries() { for (const [k,v] of this._pairs) yield [k,v]; }
        *keys() { for (const [k] of this._pairs) yield k; }
        *values() { for (const [,v] of this._pairs) yield v; }
        [Symbol.iterator]() { return this.entries(); }
        forEach(fn, receiver) { for (const [k,v] of this._pairs) fn.call(receiver,v,k,this); }
        toString() { return this._pairs.map(([k,v]) => encodePart(k)+'='+encodePart(v)).join('&'); }
    }
    // Text-only entries. Never enumerate a document's controls or read files.
    // This transport sends the same URL encoding as a native text form.
    function textField(v,file) {
        if (file!==undefined || (v!==null && typeof v==='object')) throw new TypeError('Text fields only');
    }
    class FormData extends URLSearchParams {
        constructor(form) {
            if (form!==undefined) throw new TypeError('Explicit fields only');
            super();
        }
        append(k,v,file) {
            textField(v,file);
            super.append(k,v);
        }
        set(k,v,file) {
            textField(v,file);
            super.set(k,v);
        }
    }
    class URL {
        constructor(input, base) {
            let s = String(input).trim();
            if (s.length >= 4096 || /[\x00-\x1f\\]/.test(s)) throw new TypeError('Invalid URL');
            // Opaque URLs may be inspected by delegated click handlers, but
            // their null origin can never match the page's HTTP(S) origin.
            const opaque=/^([a-z][\w+.-]*:)([^?#]*)(\?[^#]*)?(#.*)?$/i.exec(s);
            if (opaque && !/^https?:$/i.test(opaque[1])) {
                this.protocol=opaque[1].toLowerCase(); this.hostname=this.port='';
                this.pathname=opaque[2]; this.search=opaque[3] || ''; this.hash=opaque[4] || ''; return;
            }
            if (!/^[a-z][\w+.-]*:/i.test(s)) {
                if (base === undefined) throw new TypeError('Missing base URL');
                const b = new URL(base);
                if (s.startsWith('//')) s=b.protocol+s;
                else if (s.startsWith('/')) s=b.origin+s;
                else if (!s || s[0]==='#') s=b.origin+b.pathname+b.search+s;
                else if (s[0]==='?') s=b.origin+b.pathname+s;
                else s=b.origin+b.pathname.slice(0,b.pathname.lastIndexOf('/')+1)+s;
            }
            const m=/^(https?:)\/\/(\[[\da-f:.]+\]|[^:/?#\s@]+)(?::(\d+))?([^?#]*)(\?[^#]*)?(#.*)?$/i.exec(s);
            if (!m || Number(m[3])>65535) throw new TypeError('Invalid URL');
            this.protocol=m[1].toLowerCase(); this.hostname=m[2].toLowerCase();
            this.port=+m[3]===(this.protocol==='https:' ? 443 : 80) ? '' : m[3] || '';
            const path=(m[4] || '/').split('/'), parts=[];
            for (let i=1;i<path.length;i++) {
                const p=path[i];
                if (p==='..') parts.pop();
                if (p!=='.' && p!=='..') parts.push(p);
                else if (i+1===path.length) parts.push('');
            }
            this.pathname='/'+parts.join('/').replaceAll(' ','%20');
            this.search=m[5] || ''; this.hash=m[6] || '';
        }
        get host() { return this.hostname+(this.port ? ':'+this.port : ''); }
        get origin() { return this.hostname ? this.protocol+'//'+this.host : 'null'; }
        get href() { return (this.hostname ? this.origin : this.protocol)+this.pathname+this.search+this.hash; }
        get search() { return this._search; }
        set search(s) {
            s=String(s).replace(/^\?/,'').replaceAll(' ','%20').replaceAll('#','%23');
            this._search=s ? '?'+s : '';
            if (this._params) this._params._pairs=new URLSearchParams(s)._pairs;
        }
        get searchParams() {
            if (!this._params) {
                this._params=new URLSearchParams(this.search);
                this._params._change=()=>{const s=String(this._params); this._search=s ? '?'+s : '';};
            }
            return this._params;
        }
        toString() { return this.href; }
        toJSON() { return this.href; }
    }
    const origin=new URL(address).origin;
    const base=()=>new URL(document.querySelector('base[href]')?.getAttribute('href') ?? '',address).href;
    class Request {
        constructor(input,init={}) {
            const src=input instanceof Request ? input : null;
            this.url=new URL(src ? src.url : input,base()).href;
            this.method=String(init.method ?? src?.method ?? 'GET').toUpperCase();
            this.credentials=init.credentials ?? src?.credentials ?? 'same-origin';
            this.signal=init.signal ?? src?.signal;
            this.body=null;
            if (this.method==='POST' && (init.body instanceof URLSearchParams || (init.body===undefined && src?.body))) {
                this.body=init.body===undefined ? src.body : String(init.body);
                if (!this.body || this.body.length>16384 || !/^[a-zA-Z0-9%*+_.=&-]+$/.test(this.body))
                    throw new TypeError('Invalid form data');
            } else if (this.method!=='GET' || init.body!=null) throw new TypeError('Unsupported method or body');
        }
        clone() { return new Request(this); }
    }
    class Response {
        constructor(body='', init={}) {
            this._text=String(body); this.bodyUsed=false;
            this.status=init.status ?? 200; this.url=init.url || '';
            this.ok=this.status>=200 && this.status<300;
            this.redirected=!!init.redirected;
            const type=init.type || null;
            this.headers={get:k=>String(k).toLowerCase()==='content-type' ? type : null};
        }
        async text() {
            if (this.bodyUsed) throw new TypeError('Body already read');
            this.bodyUsed=true;
            const text=this._text; this._text=null;
            return text;
        }
        async json() { return JSON.parse(await this.text()); }
        clone() {
            if (this.bodyUsed) throw new TypeError('Body already read');
            return new Response(this._text,{status:this.status,url:this.url,redirected:this.redirected,
                type:this.headers.get('content-type')});
        }
    }
    function fetch(input, init={}) {
        return new PromiseType((resolve,reject)=>{
            const request=new Request(input,init);
            if (request.credentials==='include' || request.signal?.aborted || count>=16)
                throw new TypeError('Unsupported request');
            const url=new URL(request.url); url.hash='';
            if (url.origin!==origin || url.href.length>=4096) throw new TypeError('Unsupported URL');
            const item={url:url.href,body:request.body,resolve,reject,signal:request.signal,next:null};
            count++;
            enqueue(item);
        });
    }
    class XMLHttpRequest {
        constructor() { this.readyState=this.status=0; this.responseType=this.responseText=''; this.response=null; this._id=0; }
        addEventListener(t,fn) { ((this._events ??= Object.create(null))[t] ??= new Set()).add(fn); }
        removeEventListener(t,fn) { this._events?.[t]?.delete(fn); }
        _event(type) {
            for (const fn of [this['on'+type],...(this._events?.[type] || [])]) {
                try { fn?.call(this,{type,target:this,currentTarget:this}); } catch {}
            }
        }
        _state(n) { this.readyState=n; this._event('readystatechange'); }
        open(method,url,async=true) {
            if (!async || String(method).toUpperCase()!=='GET') throw new TypeError('Only asynchronous GET is available');
            ++this._id; this._url=String(url); this._sent=false; this.status=0;
            this.responseText=this.responseURL=''; this.response=this._headers=null; this._state(1);
        }
        setRequestHeader(k) {
            if (!/^(accept|x-requested-with|cache-control|if-modified-since)$/i.test(k)) throw new TypeError('Unsupported header');
        }
        getResponseHeader(k) { return this._headers?.get(k) ?? null; }
        getAllResponseHeaders() { const t=this.getResponseHeader('content-type'); return t ? 'content-type: '+t+'\r\n' : ''; }
        abort() { ++this._id; this.readyState=this.status=0; if (this._sent) { this._sent=false; this._event('abort'); this._event('loadend'); } }
        send() {
            if (this.readyState!==1 || this._sent) throw new Error('Invalid state');
            const id=++this._id; this._sent=true;
            fetch(this._url,{credentials:this.withCredentials ? 'include' : 'omit'}).then(async r=>{
                if (id!==this._id) return;
                this.responseURL=r.url; this.status=r.status; this._headers=r.headers; this._state(2);
                const text=await r.text();
                if (id!==this._id) return;
                this.responseText=text; this._state(3);
                if (id!==this._id) return;
                if (this.responseType==='json') { try { this.response=JSON.parse(text); } catch { this.response=null; } }
                else this.response=text;
                this._sent=false; this._state(4); this._event('load'); this._event('loadend');
            },()=>{
                if (id!==this._id) return;
                this._sent=false; this._state(4); this._event('error'); this._event('loadend');
            });
        }
    }
    return {URL, URLSearchParams, FormData, Request, Response, fetch, XMLHttpRequest, base};
})
