// The host collects a URL and optional encoded text fields between turns.
(init => function (html, external, now, address, readNetwork) {
    'use strict';
    const dom = init(html, external, now, address);
    html = external = null;
    if (!dom || !address) return dom;
    const win = globalThis, PromiseType = Promise;
    let first, last, api;

    // Per-document scratch storage only. Pages and tabs never share this
    // state. Defer the map and proxy until a script actually reads the API.
    function storage() {
        const data=new Map();
        let used=0;
        function setItem(k,v) {
            k=String(k); v=String(v);
            const size=used+v.length+(data.has(k) ? -data.get(k).length : k.length);
            if (size>32768 || (data.size>=256 && !data.has(k))) {
                const e=new Error('Storage quota exceeded'); e.name='QuotaExceededError'; throw e;
            }
            data.set(k,v); used=size;
        }
        function removeItem(k) {
            k=String(k);
            if (data.has(k)) { used-=k.length+data.get(k).length; data.delete(k); }
        }
        const methods={setItem,removeItem,getItem:k=>data.get(String(k)) ?? null,
            key:i=>[...data.keys()][i>>>0] ?? null, clear(){data.clear(); used=0;},get length(){return data.size;}};
        return new Proxy(Object.create(null),{
            get:(_,k)=>k in methods ? methods[k] : data.get(k),
            has:(_,k)=>k in methods || data.has(k),
            set(_,k,v) { setItem(k,v); return true; },
            deleteProperty(_,k) { removeItem(k); return true; },
            ownKeys:()=>[...data.keys()],
            getOwnPropertyDescriptor:(_,k)=>data.has(k) ? {value:data.get(k),enumerable:true,writable:true,configurable:true} : undefined
        });
    }
    for (const name of ['localStorage','sessionStorage']) {
        let store;
        Object.defineProperty(win,name,{configurable:true,get:()=>store ??= storage()});
    }

    // Pages that never use the request API don't even read its bytecode.
    const getApi=()=>api ??= readNetwork()(address,PromiseType,item=>{
        if (last) last.next=item; else first=item;
        last=item;
    });
    Object.defineProperty(document,'baseURI',{get:()=>getApi().base()});
    for (const key of ['URL','URLSearchParams','FormData','Request','Response','fetch','XMLHttpRequest']) {
        const install=value=>Object.defineProperty(win,key,{configurable:true,enumerable:true,writable:true,value});
        Object.defineProperty(win,key,{configurable:true,enumerable:true,set:install,get(){
            const value=getApi()[key]; install(value); return value;
        }});
    }
    return (op,id,time,value,url,type,view)=>{
        if (op==='request') return first?.url ?? null;
        if (op==='body') return first?.body ?? null;
        if (op==='response' && first) {
            const item=first;
            first=item.next; if (!first) last=null;
            if (!id || item.signal?.aborted) item.reject(new TypeError('Data request failed'));
            else item.resolve(new api.Response(value,{status:id,url,type,redirected:item.url!==url}));
        }
        const result=dom(op,id,time,value,url,type,view);
        return op==='due' && first && result===null ? -1 : result;
    };
})
