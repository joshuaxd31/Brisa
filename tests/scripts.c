#include "../script.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s: %s\n", __FILE__, __LINE__, __func__, #expr); \
    exit(EXIT_FAILURE); \
} } while (0)

/* Optional direct lifetime checks: -DTRACK_VM -Wl,--wrap=JS_FreeRuntime */
#ifdef TRACK_VM
#include "../vendor/quickjs/quickjs.h"
static int releases;
void __real_JS_FreeRuntime(JSRuntime *rt);
void __wrap_JS_FreeRuntime(JSRuntime *rt) {
    ++releases;
    __real_JS_FreeRuntime(rt);
}
#define CHECK_RELEASES(n) CHECK(releases==base+(n))
#else
#define CHECK_RELEASES(n) ((void)0)
#endif

static Script *open_page(const char *html,const char *external) {
    Script *s=script_open(html,(int)strlen(html),external,external?(int)strlen(external):0);
    CHECK(s);
    int n=-1;
    const char *out=script_html(s,&n);
    CHECK(out && n==(int)strlen(out) && n<=1024*1024);
    return s;
}

static void contains(Script *s,const char *needle) {
    const char *out=script_html(s,NULL);
    if (!out || !strstr(out,needle)) {
        fprintf(stderr,"Expected %s in %.800s\n",needle,out?out:"(null)");
        exit(EXIT_FAILURE);
    }
}

static void inputs(void) {
    int len=1;
    script_free(NULL);
    CHECK(!script_html(NULL,&len) && !len);
    CHECK(!script_click(NULL,"a") && !script_tick(NULL) && !script_delay(NULL));
    CHECK(!script_open(NULL,0,NULL,0));
    CHECK(!script_open("<p>no VM</p>",12,NULL,0));
    CHECK(!script_open("x",524289,NULL,0));
    CHECK(!script_open("x",1,"x",524289));
    CHECK(!script_open("x",1,NULL,2));
    const char *inert="<!-- <script>boom()</script> --><script type='application/json'>{}</script>";
    CHECK(!script_open(inert,(int)strlen(inert),NULL,0));
    const char bytes[]="<p id=a>ok</p><script>document.getElementById('a').textContent='span'</script>BAD";
    Script *s=script_open(bytes,(int)sizeof(bytes)-4,NULL,0);
    CHECK(s && !strstr(script_html(s,NULL),"BAD"));
    contains(s,">span</p>");
    script_free(s);
}

static void dom(void) {
    /* QuickJS can omit its retry loop only for a mandatory input anchor. */
    Script *rx=open_page("<script>const re=/^(?<word>[a-z]+)(?:,(\\d+))?$/dg;"
        "const m=re.exec('abc,123');if(!m||m.groups.word!=='abc'||m[2]!=='123'||m.indices[2][0]!==4||re.lastIndex!==7)throw 1;"
        "re.lastIndex=1;if(re.exec('abc')!==null||re.lastIndex!==0||/^a/.test('ba'))throw 2;"
        "if('ba\\nb'.search(/^a|b/)!==0||'xa\\nb'.search(/^b/m)!==3||'xa'.search(/^a|a/)!==1)throw 3;"
        "const sticky=/^a/y;sticky.lastIndex=1;if(sticky.test('aa')||!sticky.test('aa'))throw 4;"
        "if(/^$/u.test('')&&/^a(?:b|c)$/i.test('AC')&&/^/.exec('abc').index===0)document.title='anchors'</script>",NULL);
    contains(rx,"<title>anchors</title>");
    script_free(rx);
    Script *s=open_page("<!DOCTYPE html><html><head><title>Old &amp; new</title></head><body>"
        "<p id='o' class='card' style='color:red'><b>A&amp;B</b></p>"
        "<script>const o=document.getElementById('o'); const msg=o.textContent;"
        "document.title += ' ✓'; o.style.backgroundColor='blue';</script>"
        "<script src='local.js'>document.title='ignored'</script>"
        "<script>document.addEventListener('DOMContentLoaded',()=>{"
        "const p=document.querySelector('body p.card'); p.innerHTML='<i>'+value+'</i>';"
        "const x=document.createElement('div'); x.id='done'; x.textContent=msg+' <img> café';"
        "document.body.appendChild(x); }); document.write('<b>here</b>')</script>"
        "<footer>after</footer></body></html>","const value = [1,2,3].map(x=>x*x).join('-');");
    contains(s,"<title>Old &amp; new ✓</title>");
    contains(s,"style=\"color:red;background-color:blue\"");
    contains(s,"<i>1-4-9</i>");
    contains(s,"<div id=\"done\">A&amp;B &lt;img&gt; café</div>");
    contains(s,"<b>here</b><footer>after</footer>");
    CHECK(!strstr(script_html(s,NULL),"script"));
    script_free(s);
    s=open_page("<p id=out></p>","window.onload=()=>document.querySelector('#out').textContent='bundle'");
    contains(s,">bundle</p>");
    script_free(s);
    s=open_page("<body onload=\"document.title='loaded'\">ok</body>",NULL);
    contains(s,"<title>loaded</title>");
    script_free(s);
}

static void raw_data(void) {
    Script *s=open_page("<p title=\"<script>document.title='attr'</script>\">text</p>"
        "<!--<script>document.title='comment'</script>-->"
        "<style>/* <script>document.title='style'</script> */</style>"
        "<textarea><script>document.title='area'</script></textarea>"
        "<SCRIPT type='text/javascript'>const fake='<img src=bogus><button onclick=bad()>oops</button>';"
        "const nested='<script>document.title=1<\\/script>';"
        "document.body.innerHTML+='<p id=ok>safe</p><script>document.title=2<\\/script>';</SCRIPT>"
        "<script type='application/ld+json'>document.title='data'</script>"
        "<script>if(!document.title&&!document.querySelector('img'))document.title='clean';</script>",NULL);
    contains(s,"<title>clean</title>");
    contains(s,">safe</p>");
    CHECK(!strstr(script_html(s,NULL),"bogus"));
    CHECK(!strstr(script_html(s,NULL),"data-brisa-click"));
    script_free(s);
}

static void selectors(void) {
    Script *s=open_page("<body><section class='box'><p id=a class='red quiet'>here</p><p>there</p></section>"
        "<script>const box=document.querySelector('section'), p=box.firstElementChild;"
        "const list=p.classList; list.remove('red'); list.add('blue','blue');"
        "if(list.toggle('quiet') || !list.toggle('ok',true)) throw 1;"
        "if(box.querySelector('section p.blue')===p && p.matches('section.box #a') && "
        "p.closest('.box')===box && p.parentElement===box && box.childElementCount===2 && "
        "box.lastElementChild.textContent==='there' && document.getElementsByTagName('P').length===2 && "
        "box.getElementsByClassName('ok blue')[0]===p && list.length===2 && list.item(0)==='blue')"
        "document.title='selectors ok';"
        "for(let i=0;i<300;i++){const b=document.createElement('b'); b.textContent=i; box.appendChild(b)}"
        "</script></body>",NULL);
    contains(s,"<title>selectors ok</title>");
    contains(s,"class=\"blue ok\"");
    contains(s,"<b>298</b><b>299</b></section>");
    script_free(s);
}

static void nodes(void) {
    const char html[]="<main data-row-id=7>A&amp;B<b>bold</b>end</main>"
        "<template><em id=hidden>template</em></template>"
        "<script type='application/json' id=data>{\"caption\":\"A&amp;<B>\"}</script>"
        "<script>const d=document, m=d.querySelector('main'), list=m.childNodes;"
        "function ok(x){if(!x)throw 'failed'}"
        "ok(d.defaultView===window && d.nodeType===9 && m.ownerDocument===d && m.isConnected);"
        "ok(d.URL===String(location) && location.pathname==='/path' && location.search==='?q=123' && "
        "location.hash==='#jump' && location.origin==='https://example.org:8443' && location.port==='8443');"
        "ok(m.dataset.rowId==='7' && Object.keys(m.dataset).join()==='rowId');"
        "delete m.dataset.rowId;m.dataset.pageNo=8;ok(m.getAttribute('data-page-no')==='8');"
        "const a=m.firstChild,b=m.firstElementChild,z=m.lastChild;"
        "ok(a===list[0] && a.data==='A&B' && a.nodeValue===a.data && a.nextSibling===b && "
        "z.previousElementSibling===b && list.length===3 && list.item(3)===null && !(3 in list));"
        "m.insertBefore(z,a); m.insertBefore(a,a);ok(z===list[0] && a===list[1]);"
        "const f=d.createDocumentFragment(), t=d.createTextNode('a'), c=d.createComment('inert');"
        "f.append(c,t); m.replaceChild(f,b); t.data='<t>';a.nodeValue='!';"
        "ok(!f.firstChild && t.parentNode===m && !b.isConnected && c.nodeType===8 && list.length===4);"
        "ok(m.childElementCount===0 && m.textContent==='end!<t>' && m.innerHTML==='end!&lt;t&gt;');"
        "const temp=d.querySelector('template');ok(!d.getElementById('hidden'));"
        "const copy=d.importNode(temp.content,true);m.prepend(copy);"
        "ok(m.firstChild!==temp.content.firstChild && m.contains(t) && !copy.hasChildNodes());"
        "const clone=m.cloneNode(true);clone.lastChild.data='changed';ok(t.data==='<t>');"
        "let caught=false;try{m.firstElementChild.appendChild(m)}catch{caught=true}ok(caught && m.isConnected);"
        "t.replaceWith('OK');ok(!t.isConnected);m.removeChild(z);"
        "ok(JSON.parse(d.querySelector('#data').textContent).caption==='A&amp;<B>');"
        "let frame=requestAnimationFrame(()=>d.title='bad');cancelAnimationFrame(frame);"
        "requestAnimationFrame(ms=>{if(ms>=16)d.title+=' frame'});d.title='nodes';</script>";
    Script *s=script_open_at(html,sizeof html-1,NULL,0,L"https://example.org:8443/path?q=123#jump",NULL);
    CHECK(s);
    contains(s,"<title>nodes</title>");
    contains(s,"<main data-page-no=\"8\"><em id=\"hidden\">template</em>!OK</main>");
    CHECK(!strstr(script_html(s,NULL),"inert") && !strstr(script_html(s,NULL),"caption"));
    Sleep(25);
    CHECK(script_tick(s) && !script_active(s));
    contains(s,"<title>nodes frame</title>");
    script_free(s);
}

static void clicks(void) {
    Script *s=open_page("<button id='more' onclick=\"this.textContent=+this.textContent+1\">2</button>"
        "<span id=log></span><script>const btn=document.querySelector('button');"
        "btn.addEventListener('click',e=>{Promise.resolve().then(()=>{"
        "document.querySelector('#log').textContent=e.target.textContent})});</script>",NULL);
    contains(s,"data-brisa-click=\"more\"");
    CHECK(!script_click(s,NULL) && !script_click(s,"missing"));
    CHECK(script_click(s,"more"));
    contains(s,"<span id=\"log\">3</span>");
    script_consumed(s);
    CHECK(!script_html(s,NULL) && script_active(s));
    script_consumed(s);
    CHECK(script_click(s,"more"));
    contains(s,"<span id=\"log\">4</span>");
    script_free(s);
    s=open_page("<button onclick='this.textContent=&quot;clicked&quot;'>ok</button>",NULL);
    char id[100];
    const char *p=strstr(script_html(s,NULL),"data-brisa-click=\"");
    CHECK(p && sscanf(p,"data-brisa-click=\"%99[a-zA-Z0-9_-]\"",id)==1);
    CHECK(script_click(s,id) && !script_click(s,id));
    contains(s,">clicked</button>");
    script_consumed(s);
    CHECK(!script_click(s,id) && !script_html(s,NULL));
    script_free(s);
}

static void modules(void) {
    char names[IMPORT_BYTES];
    const char deps[]="import {a} from './a.js';import './a.js';export * from '../b.js';"
        "// import '/ignored'\nconst x=`import 'not-code'`;import('dynamic');while(true){}";
    const char wanted[]="./a.js\0../b.js";
    CHECK(script_imports(deps,sizeof deps-1,names)==sizeof wanted && !memcmp(names,wanted,sizeof wanted));
    const char invalid[]="import 'x';const !";
    CHECK(!script_imports(invalid,sizeof invalid-1,names));
    Script *s=open_page("<div id=root></div><script type=module>export const n=await Promise.resolve(42);"
        "document.querySelector('#root').textContent=label+n;</script>"
        "<script nomodule>document.title='wrong'</script>"
        "<script>const label='value '; document.title=typeof n</script>"
        "<script type=module>import 'missing';document.title='wrong'</script>"
        "<script type=module>const n=1;document.title+=' ok'</script>",NULL);
    contains(s,"<title>undefined ok</title>");
    contains(s,"<div id=\"root\">value 42</div>");
    script_free(s);
    const char html[]="<script src=missing></script><script src=b defer></script>"
        "<script>document.title+='2'</script><script src=c></script><script type=module src=d></script>";
    const char files[]="\0\2document.title+='4'\0\3document.title+='3'\0\4export const x=5;document.title+=x";
    s=script_open(html,sizeof html-1,files,sizeof files-1);
    contains(s,"<title>2345</title>");
    script_free(s);
}

static void timers(void) {
    Script *s=open_page("<p>timer</p><script>clearTimeout(setTimeout(()=>document.title='bad',0));"
        "setTimeout(x=>queueMicrotask(()=>document.title=x),0,'tick');</script>",NULL);
    CHECK(script_delay(s)==16 && script_tick(s));
    contains(s,"<title>tick</title>");
    CHECK(!script_tick(s) && !script_delay(s));
    script_free(s);
    s=open_page("<script>let count=0;function again(){document.title=++count;setTimeout(again,0)}"
                "setTimeout(again,0)</script>",NULL);
    for (int i=0;i<256;i++) CHECK(script_tick(s));
    CHECK(!script_tick(s));
    contains(s,"<title>256</title>");
    script_free(s);
}

static void lifecycle(void) {
#ifdef TRACK_VM
    int base=releases;
#endif
    Script *s=open_page("<body onload=\"queueMicrotask(()=>document.title='done')\">"
        "<button id=b onclick='document.title=1'>ok</button>"
        "<script>document.querySelector('button').onclick=null;"
        "clearTimeout(setTimeout(()=>document.title='bad',0))</script></body>",NULL);
    contains(s,"<title>done</title>");
    CHECK_RELEASES(1);
    CHECK(!strstr(script_html(s,NULL),"data-brisa-click"));
    CHECK(!script_delay(s) && !script_tick(s) && !script_click(s,"b"));
    contains(s,"<title>done</title>");
    script_free(s);
    CHECK_RELEASES(1);

    /* A load microtask installs a click; its timer installs another click. */
    s=open_page("<button id=b>go</button><script>const b=document.querySelector('button');"
        "window.onload=()=>Promise.resolve().then(()=>b.onclick=()=>{"
        "b.onclick=null;setTimeout(()=>queueMicrotask(()=>{"
        "b.textContent='again';b.onclick=()=>{b.remove();document.title='finished'}"
        "}),0)})</script>",NULL);
    CHECK(!script_delay(s) && script_click(s,"b"));
    CHECK_RELEASES(1);
    CHECK(!strstr(script_html(s,NULL),"data-brisa-click"));
    CHECK(script_delay(s)==16 && script_tick(s));
    contains(s,">again</button>");
    CHECK_RELEASES(1);
    CHECK(!script_delay(s) && script_click(s,"b"));
    contains(s,"<title>finished</title>");
    CHECK_RELEASES(2);
    CHECK(!script_click(s,"b") && !script_tick(s));
    script_free(s);
    CHECK_RELEASES(2);

    s=open_page("<script>setTimeout(()=>document.title='last',0)</script>",NULL);
    CHECK_RELEASES(2);
    CHECK(script_tick(s));
    CHECK_RELEASES(3);
    contains(s,"<title>last</title>");
    script_free(s);

    /* Serialization itself can enqueue a job after the normal drain. */
    s=open_page("<p>old</p><script>const p=document.querySelector('p');let once=true;"
        "Object.defineProperty(p,'onclick',{get(){if(once){once=false;"
        "queueMicrotask(()=>p.textContent='late')}return null}});p.id='out'</script>",NULL);
    CHECK_RELEASES(3);
    CHECK(script_delay(s)==16 && script_tick(s));
    contains(s,">late</p>");
    CHECK_RELEASES(4);
    script_free(s);
}

static void limits(void) {
    ULONGLONG start=GetTickCount64();
    const char *cases[]={
        "<p>keep</p><script>while(true){}</script>",
        "<p>keep</p><script>Promise.resolve().then(function spin(){Promise.resolve().then(spin)})</script>",
        "<p>keep</p><script>Promise.resolve().then(()=>{for(;;){}})</script>",
        "<p>keep</p><script>let a=[];for(;;)a.push(new Uint8Array(1024*1024))</script>",
        "<p>keep</p><script>document.body.textContent='x'.repeat(1048577)</script>",
        "<p>keep</p><script>document.body.textContent='あ'.repeat(400000)</script>",
        "<p>keep</p><script>const f=()=>f();f()</script>"
    };
    for (size_t i=0;i<sizeof(cases)/sizeof(*cases);i++) {
        Script *s=open_page(cases[i],NULL);
        contains(s,"<p>keep</p>");
        CHECK(!script_tick(s));
        script_free(s);
    }
    Script *s=open_page("<button id=x onclick='while(true){}'>keep</button>",NULL);
    CHECK(!script_click(s,"x") && !script_click(s,"x"));
    contains(s,">keep</button>");
    script_free(s);
    s=open_page("<p>keep</p><script>setTimeout(()=>{while(true){}},0)</script>",NULL);
    CHECK(!script_tick(s) && !script_tick(s));
    contains(s,"<p>keep</p>");
    script_free(s);
    CHECK(GetTickCount64()-start<3000);
}

static void web(void) {
    static const WCHAR base[]=L"https://example.org/site/page";
    const char page[]="<head><base href='../assets/'></head><body><p>waiting</p><script>"
        "const url=new URL('list',document.baseURI);url.searchParams.set('q','a & b');"
        "fetch(new Request(url)).then(async r=>{const copy=r.clone(),data=await r.json();"
        "if(!r.ok || !r.redirected || r.status!==201 || !r.bodyUsed || data.x!==7 || "
        "(await copy.json()).x!==7 || r.headers.get('Content-Type')!=='application/json')throw Error();"
        "try{await r.text()}catch{document.title='loaded'}});"
        "const req=new XMLHttpRequest;req.open('GET','/next');req.responseType='json';"
        "req.onload=()=>{if(req.readyState===4&&req.status===404&&req.response.x===7)document.title+=' missing'};"
        "req.send();fetch('/bad').catch(()=>document.title+=' rejected');</script>";
    Script *s=script_open_at(page,sizeof page-1,NULL,0,base,NULL);
    CHECK(s && script_active(s) && !script_delay(s) && !script_tick(s));
    CHECK(script_request(s) && !wcscmp(script_request(s),L"https://example.org/assets/list?q=a+%26+b"));
    script_consumed(s);
    CHECK(script_response(s,201,"\xef\xbb\xbf{\"x\":7}",10,base,L"application/json"));
    contains(s,"<title>loaded</title>");
    CHECK(script_request(s) && !wcscmp(script_request(s),L"https://example.org/next"));
    CHECK(script_response(s,404,"{\"x\":7}",7,base,L"application/json"));
    contains(s,"<title>loaded missing</title>");
    CHECK(script_request(s) && !wcscmp(script_request(s),L"https://example.org/bad"));
    CHECK(script_response(s,0,NULL,0,NULL,NULL));
    contains(s,"<title>loaded missing rejected</title>");
    CHECK(!script_active(s) && !script_request(s) && !script_response(s,200,"",0,base,L""));
    script_free(s);
    const char scroll[]="<script>function end(){if(scrollY+innerHeight===document.body.scrollHeight){"
        "removeEventListener('scroll',end);document.title='end'}}addEventListener('scroll',end)</script>";
    s=script_open_at(scroll,sizeof scroll-1,NULL,0,base,NULL);
    CHECK(s && script_active(s) && !script_delay(s) && !script_scroll(s,100,500,700,900));
    CHECK(script_scroll(s,200,500,700,900) && !script_active(s));
    contains(s,"<title>end</title>");
    script_free(s);
}

static void components(void) {
    Script *s=open_page("<body><x-card n=old>Text</x-card><script>"
        "const card=document.querySelector('x-card');let log='';"
        "class Card extends HTMLElement {static observedAttributes=['n'];"
        "constructor(){super();this.attachShadow({mode:'open'}).innerHTML='<b>Label</b><slot></slot>'}"
        "attributeChangedCallback(k,a,b){log+=b} connectedCallback(){log+='+'} disconnectedCallback(){log+='-'}}"
        "customElements.whenDefined('x-card').then(c=>{if(c===Card)document.title=log});"
        "customElements.define('x-card',Card);card.remove();card.setAttribute('n','new');document.body.append(card);"
        "const other=document.createElement('x-card');document.body.append(other);other.remove();"
        "if(!(card instanceof Card) || !card.shadowRoot.firstChild.isConnected || card.querySelector('b') || "
        "card.innerHTML!=='Text'||other.isConnected || !(new Card() instanceof HTMLElement)) log='bad';"
        "</script>",NULL);
    contains(s,"<title>old+-new++-</title>");
    contains(s,"<template shadowrootmode=\"open\"><b>Label</b><slot></slot></template>Text");
    script_free(s);
    s=open_page("<body><div><b id=old>A</b></div><script>const b=document.getElementById('old');"
        "const obs=new MutationObserver((q,o)=>{o.disconnect();if(q.length===4 && q[0].oldValue==='old' && "
        "q[1].oldValue==='A' && q[2].addedNodes[0].data==='C' && q[3].removedNodes[0]===b)document.title='observed'});"
        "obs.observe(document,{subtree:true,childList:true,attributeOldValue:true,attributeFilter:['id'],characterDataOldValue:true});"
        "b.id='new';b.className='skip';b.firstChild.data='B';b.append('C');b.remove();</script>",NULL);
    contains(s,"<title>observed</title>");
    script_free(s);
}

static void errors(void) {
    Script *s=open_page("<script>let !;</script><script>throw Error('ignored')</script>"
        "<script>if([typeof fetch,typeof XMLHttpRequest,typeof os,typeof std,typeof require,"
        "typeof process,typeof document.cookie,typeof localStorage].every(x=>x==='undefined'))"
        "document.title='isolated'</script>",NULL);
    contains(s,"<title>isolated</title>");
    script_free(s);
    const char html[]="<script>Promise.allSettled([fetch('https://other.example/'),fetch('file:///x'),"
        "fetch('/x',{method:'POST'}),fetch('/x',{credentials:'include'})]).then(r=>{"
        "if(r.every(x=>x.status==='rejected') && typeof XMLHttpRequest==='function' && "
        "[typeof os,typeof std,typeof require,typeof process,typeof document.cookie]"
        ".every(x=>x==='undefined'))document.title='restricted'})</script>";
    s=script_open_at(html,sizeof html-1,NULL,0,L"https://example.org/",NULL);
    contains(s,"<title>restricted</title>");
    CHECK(!script_request(s) && !script_active(s));
    script_free(s);
}

static void interactions(void) {
    const WCHAR base[]=L"https://example.org/app";
    const char storage[]="<script>const s=localStorage; if(s.length)throw 1; s.setItem('a',0);s.b=23;"
        "if(s.a!=='0'||s.getItem('b')!=='23'||s.key(0)!=='a'||s.length!==2||Object.keys(s).join()!=='a,b')throw 1;"
        "delete s.a;if(s.getItem('a')!==null||sessionStorage.length)throw 1;"
        "try{s.b='x'.repeat(32768)}catch(e){if(e.name==='QuotaExceededError'&&s.b==='23')document.title='bounded'}"
        "</script>";
    for (int i=0;i<2;i++) {
        Script *s=script_open_at(storage,sizeof storage-1,NULL,0,base,NULL);
        contains(s,"<title>bounded</title>"); script_free(s);
    }
    const char routing[]="<body><a id=route href='#next'>Next</a><a id=plain href='page'>Plain</a>"
        "<a id=btn href='javascript:void(0)'>Local</a><p id=phrase>Click twice</p><script>"
        "const uuid=crypto.randomUUID(); if(!/^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/.test(uuid)||uuid===crypto.randomUUID())throw 1;"
        "let log='';addEventListener('popstate',()=>log+='p');addEventListener('hashchange',e=>{"
        "if(e.newURL===location.href && e.oldURL===location.origin+'/app' && document.URL===e.newURL && history.length===2)document.title=log+location.hash});"
        "document.addEventListener('click',{handleEvent(e){if(e.target.id==='btn' && e.target instanceof HTMLAnchorElement){"
        "e.stopImmediatePropagation();document.title+=' local'}}});"
        "document.addEventListener('click',e=>{if(e.target.id==='btn')document.title='bad'});"
        "document.querySelector('#phrase').ondblclick=e=>{if(e.detail===2)document.title+=' double'};</script>";
    Script *s=script_open_at(routing,sizeof routing-1,NULL,0,base,NULL);
    contains(s,"id=\"plain\" href=\"page\"");
    CHECK(script_click(s,"route")); contains(s,"<title>p#next</title>");
    CHECK(script_click(s,"btn")); CHECK(script_dblclick(s,"phrase"));
    contains(s,"<title>p#next local double</title>"); script_free(s);
    s=open_page("<body><input id=a name=g type=radio checked><input id=b name=g type=radio>"
        "<textarea id=area>first &amp; last</textarea><script>const [a,b]=document.getElementsByName('g');"
        "let cancel=true,events='';b.onclick=e=>{if(cancel){cancel=false;e.preventDefault()}};"
        "b.onchange=()=>{if(!a.checked && b.checked && document.querySelector(':checked')===b)document.title='second'};"
        "const t=document.querySelector('#area');if(t.value!=='first & last')throw 1;"
        "t.oninput=()=>events+='i';t.onchange=()=>{if(t.value==='1\\n2\\n3' && t.selectionEnd===5)document.title+=events+'c'};"
        "t.onkeydown=()=>document.title='bad'</script>",NULL);
    CHECK(!script_click(s,"b")); CHECK(script_click(s,"b")); CHECK(!script_click(s,"b"));
    contains(s,"<title>second</title>");
    char id[32]; const char *p=strstr(script_html(s,NULL),"data-brisa-input=");
    CHECK(p && sscanf(p,"data-brisa-input=\"%31[0-9]\"",id)==1);
    CHECK(script_input(s,id,L"1\r\n2\r3")); contains(s,"<title>secondic</title>");
    contains(s,">1\n2\n3</textarea>"); CHECK(!script_input(s,id,L"1\r\n2\r\n3")); script_free(s);
    s=open_page("<body><x-host></x-host><script>const h=document.querySelector('x-host');"
        "const r=h.attachShadow({mode:'open'});r.innerHTML='<x-inner></x-inner><!--tail-->';"
        "const w=document.createTreeWalker(r,129);const inner=w.nextNode();"
        "inner.attachShadow({mode:'closed'}).innerHTML='<b>inside</b>';inner.after(document.createElement('em'));"
        "if(!inner.shadowRoot && w.nextNode().localName==='em' && w.nextNode().data==='tail' && !w.nextNode())document.title='live'</script>",NULL);
    contains(s,"<title>live</title>"); contains(s,"<template shadowrootmode=\"closed\"><b>inside</b></template>");
    script_free(s);
    s=open_page("<body><div></div><script>const d=document,root=d.querySelector('div');"
        "root.innerHTML=' hi <a>Hello <b>abc</b></a>abc<i>T</i><!--end--><u>z</u>';"
        "const w=d.createTreeWalker(root,129,n=>n.localName==='a'?2:n.localName==='i'?3:1);"
        "if(w.nextNode().data!=='end')throw 1;const x=d.createElement('em');w.currentNode.after(x);"
        "if(w.nextNode()!==x||w.nextNode().localName!=='u'||w.nextNode())throw 2;"
        "const t=d.createTreeWalker(root,4);let s='',n;while(n=t.nextNode()){if(n!==n.parentNode.firstChild&&n.data!=='abc')throw 3;s+=n.data}"
        "if(s!==' hi Hello abcabcTz')throw 4;"
        "let calls=0;customElements.define('x-live',class extends HTMLElement{constructor(){super();calls++}connectedCallback(){calls++}});"
        "const inert=new DOMParser().parseFromString('<div><x-live>ok</x-live></div>','text/html');"
        "customElements.upgrade(inert.body);if(calls)throw 5;root.append(inert.querySelector('x-live'));"
        "if(calls===2)document.title='adopted'</script>",NULL);
    contains(s,"<title>adopted</title>");
    script_free(s);
}

static void forms(void) {
    Script *s=open_page("<body><form id=lookup name=find><input name=q required><button id=go>Find</button></form>"
        "<input form=lookup name=outside value=2><form id=other><button id=wrong>Other</button></form>"
        "<script>const list=document.forms,f=list.find,els=f.elements,q=els.q,b=els.go;"
        "if(list!==document.forms || f!==list[0] || list.item(2)!==null || list.namedItem('lookup')!==f || "
        "!(f instanceof HTMLFormElement) || els!==f.elements || q.form!==f || f.length!==3 || els.outside.form!==f) throw 1;"
        "els.outside.remove();list.other.remove();if(els.length!==2 || list.length!==1 || [...els][1]!==b)throw 2;"
        "let bad=0,count=0;try{f.requestSubmit(q)}catch(e){if(e instanceof TypeError)bad++}"
        "try{f.requestSubmit(document.createElement('button'))}catch(e){if(e.name==='NotFoundError')bad++}"
        "q.addEventListener('invalid',()=>document.title='invalid '+bad);"
        "f.addEventListener('submit',e=>{e.preventDefault();f.requestSubmit()});"
        "document.addEventListener('submit',e=>{if(e instanceof SubmitEvent && e.defaultPrevented && e.target===f && e.submitter===b)"
        "document.title=++count+':'+q.value}); f.requestSubmit()</script></body>",NULL);
    contains(s,"<title>invalid 2</title>"); contains(s,"data-brisa-click=\"go\"");
    char id[32]; const char *p=strstr(script_html(s,NULL),"data-brisa-input=");
    CHECK(p && sscanf(p,"data-brisa-input=\"%31[0-9]\"",id)==1);
    CHECK(script_input(s,id,L"café")); contains(s,"<title>1:café</title>");
    CHECK(script_click(s,"go")); contains(s,"<title>2:café</title>"); CHECK(!script_request(s));
    script_free(s);
    s=open_page("<form hidden onsubmit='document.title=1'><input type=hidden name=js_challenge></form>"
        "<form method=post onsubmit='document.title=2'><input name=q></form>"
        "<form onsubmit='document.title=3'><input name=q><input type=password></form>"
        "<script>document.title='inert';document.forms[0].requestSubmit()</script>",NULL);
    contains(s,"<title>inert</title>"); CHECK(!strstr(script_html(s,NULL),"data-brisa-input"));
    CHECK(!script_request(s)); script_free(s);
}

static void scroll_requests(void) {
    CHECK(script_take_scroll(NULL)==-1);
    Script *s=open_page("<p>Contents</p><script>scrollTo(0,20);scroll(0,40);"
        "queueMicrotask(()=>{scrollTo({top:48.6});scrollTo({left:10})})</script>",NULL);
    /* A pending request survives both VM shutdown and snapshot consumption. */
    script_consumed(s);
    CHECK(script_active(s) && !script_delay(s) && !script_tick(s));
    CHECK(script_take_scroll(s)==49 && script_take_scroll(s)==-1 && !script_active(s));
    script_free(s);

    s=open_page("<button id=jump>Jump</button><script>scrollTo(0,99);"
        "const positions=[12.4,-3,1e12,Infinity];"
        "document.querySelector('button').onclick=()=>scrollTo(0,positions.shift())</script>",NULL);
    /* The first click replaces an unconsumed request from the previous turn.
       The UI applies the document-specific limit after CSS pixel conversion. */
    const int expected[]={12,0,0x3ffffff,0};
    script_consumed(s);
    for (size_t i=0;i<ARRAYSIZE(expected);i++) {
        CHECK(!script_click(s,"jump") && !script_html(s,NULL));
        CHECK(script_take_scroll(s)==expected[i] && script_take_scroll(s)==-1);
    }
    script_free(s);
}

static int box_id(Script *s,const char *tag) {
    const char *p=strstr(script_html(s,NULL),tag);
    CHECK(p && strchr(p,'>'));
    const char *attr=strstr(p,"data-brisa-box=");
    int id;
    CHECK(attr && attr<strchr(p,'>') && sscanf(attr,"data-brisa-box=\"%d\"",&id)==1 && id>0);
    return id;
}

static void geometry(void) {
    const char html[]="<html><body><article>Notes</article><button id=read>Read</button><script>"
        "const a=document.querySelector('article'), b=document.querySelector('button');"
        "if(a.getBoundingClientRect().width!==0)throw 1;"
        "let scrolls=0;document.addEventListener('scroll',()=>scrolls++);"
        "b.addEventListener('click',()=>{const r=a.getBoundingClientRect(), c=b.getBoundingClientRect(),"
        "root=document.scrollingElement;"
        "if(root!==document.documentElement || root.scrollTop!==scrollY || pageYOffset!==scrollY || "
        "root.clientWidth!==innerWidth || root.clientHeight!==innerHeight || root.scrollHeight!==document.body.scrollHeight || "
        "r.x!==r.left || r.y!==r.top || r.right!==r.left+r.width || r.bottom!==r.top+r.height)throw 1;"
        "if(r.height)scrollTo({top:r.top+scrollY});"
        "document.title=[scrolls,scrollY,innerWidth,innerHeight,root.scrollHeight,r.x,r.y,r.width,r.height,c.x,c.y].join(':')"
        "})</script></body></html>";
    Script *s=script_open_at(html,sizeof html-1,NULL,0,L"https://localhost/notes/",NULL);
    CHECK(s && script_html(s,NULL));
    /* Layout reports physical document bounds; the viewport is already in CSS pixels.
       Deliver the primed button before the explicitly measured article. */
    ScriptBox boxes[]={ {.id=box_id(s,"<button"),.bounds={15,75,165,105}},
                        {.id=box_id(s,"<article"),.bounds={-10,181,290,271}} };
    CHECK(boxes[0].id!=boxes[1].id);
    ScriptView v={.pos=50,.height=240,.extent=900,.width=480,.scale=144,.count=2,.boxes=boxes};
    script_consumed(s);
    CHECK(!script_view(s,NULL) && !script_view(NULL,&v));
    CHECK(!script_view(s,&(ScriptView){.scale=96,.scrolled=TRUE,.count=1}));
    CHECK(!script_view(s,&(ScriptView){.scrolled=TRUE,.count=2,.boxes=boxes}));
    CHECK(!script_view(s,&v) && !script_html(s,NULL));
    CHECK(script_click(s,"read") && script_take_scroll(s)==121);
    contains(s,"<title>0:50:480:240:900:-7:71:200:60:10:0</title>");
    v.pos=150; v.scrolled=TRUE;
    CHECK(!script_view(s,&v) && script_click(s,"read") && script_take_scroll(s)==121);
    contains(s,"<title>1:150:480:240:900:-7:-29:200:60:10:-100</title>");
    v.scrolled=FALSE; v.count=1; /* A missing box must not retain its previous rectangle. */
    CHECK(!script_view(s,&v) && script_click(s,"read") && script_take_scroll(s)==-1);
    contains(s,"<title>1:150:480:240:900:0:0:0:0:10:-100</title>");
    script_free(s);
}

static void intersections(void) {
    Script *s=open_page("<article>Next chapter</article><script>const a=document.querySelector('article');"
        "let calls=0;const io=new IntersectionObserver((entries,o)=>{const e=entries[0],r=e.intersectionRect;"
        "if(o!==io || entries.length!==1 || e.target!==a || e.rootBounds.width!==innerWidth || e.rootBounds.height!==200)throw 1;"
        "document.title=[++calls,e.isIntersecting,e.intersectionRatio,e.boundingClientRect.top,r.top,r.height].join(':');"
        "if(!e.isIntersecting && calls>1)o.unobserve(a)},{threshold:[1,0.5]});"
        "if(io.thresholds.join()!=='0.5,1')throw 1;io.observe(a);io.observe(a)</script>",NULL);
    ScriptBox box={.id=box_id(s,"<article"),.bounds={20,220,120,320}};
    ScriptView v={.height=200,.width=160,.extent=800,.scale=96,.count=1,.boxes=&box};
    CHECK(script_active(s) && !script_delay(s) && script_view(s,&v));
    contains(s,"<title>1:false:0:220:0:0</title>");
    v.scrolled=TRUE; v.pos=45;
    CHECK(script_view(s,&v)); contains(s,"<title>2:true:0.25:175:175:25</title>");
    script_consumed(s);
    v.pos=55; /* Moving within the same threshold interval must not notify. */
    CHECK(!script_view(s,&v) && !script_html(s,NULL));
    v.pos=70;
    CHECK(script_view(s,&v)); contains(s,"<title>3:true:0.5:150:150:50</title>");
    v.pos=120;
    CHECK(script_view(s,&v)); contains(s,"<title>4:true:1:100:100:100</title>");
    v.pos=270;
    CHECK(script_view(s,&v)); contains(s,"<title>5:true:0.5:-50:0:50</title>");
    v.scrolled=FALSE; v.width=70; /* Half the width and half the height remain visible. */
    CHECK(script_view(s,&v)); contains(s,"<title>6:true:0.25:-50:0:50</title>");
    v.scrolled=TRUE; v.pos=321;
    CHECK(script_view(s,&v)); contains(s,"<title>7:false:0:-101:0:0</title>");
    CHECK(!script_active(s) && !script_view(s,&v));
    script_free(s);
}

static void media_queries(void) {
    Script *s=open_page("<p>Reader</p><script>const theme=matchMedia('print, (prefers-color-scheme: dark)'),"
        "wide=matchMedia('screen and (min-width: 600px) and (prefers-color-scheme: dark)');"
        "if(theme.matches || wide.matches || !matchMedia('(prefers-color-scheme: light)').matches)throw 1;"
        "function first(e){document.title+=e.target===theme && e.matches && matchMedia('(max-width: 599px)').matches?"
        "'dark':'bad';theme.removeListener(first)}theme.addListener(first);"
        "wide.addEventListener('change',e=>{if(e.target===wide && e.media===wide.media && e.matches===wide.matches)"
        "document.title+=e.matches?'+':'-'})</script>",NULL);
    ScriptView v={.height=400,.extent=400,.width=599,.scale=96,.dark=TRUE};
    CHECK(script_active(s) && !script_delay(s) && script_view(s,&v));
    contains(s,"<title>dark</title>");
    v.width=600;
    CHECK(script_view(s,&v)); contains(s,"<title>dark+</title>");
    v.width=601;
    CHECK(!script_view(s,&v));
    v.dark=FALSE;
    CHECK(script_view(s,&v)); contains(s,"<title>dark+-</title>");
    v.dark=TRUE;
    CHECK(script_view(s,&v)); contains(s,"<title>dark+-+</title>");
    v.width=599;
    CHECK(script_view(s,&v)); contains(s,"<title>dark+-+-</title>");
    script_free(s);
    s=open_page("<p>Static theme</p><script>document.title=matchMedia('screen').matches?'yes':'no'</script>",NULL);
    contains(s,"<title>yes</title>");
    script_consumed(s); CHECK(!script_active(s));
    script_free(s);
    s=open_page("<p>Once</p><script>const m=matchMedia('(prefers-color-scheme: dark)');"
        "m.onchange=()=>{document.title='changed';m.onchange=null}</script>",NULL);
    CHECK(script_active(s) && script_view(s,&v));
    contains(s,"<title>changed</title>");
    script_consumed(s); CHECK(!script_active(s));
    script_free(s);
}

static void inert_parser(void) {
    Script *s=open_page("<main></main><script>const parser=new DOMParser();let ran=0;"
        "window.onload=()=>{if(ran)document.title='bad'};"
        "const d=parser.parseFromString('<html><head><title>Draft</title></head><body>"
        "<script>ran++<\\/script><button onclick=\"ran++\">Edit</button><p>A &amp; B</p></body></html>','text/html');"
        "const p=d.querySelector('p'), b=d.querySelector('button');b.click();"
        "d.body.insertAdjacentHTML('beforeend','<button onclick=\"ran++\">Save</button>');d.body.lastElementChild.click();"
        "if(d.defaultView!==null || d.title!=='Draft' || p.ownerDocument!==d || document.querySelector('p') || ran)throw 1;"
        "const copy=document.importNode(p,true);document.querySelector('main').append(copy);p.textContent='new';"
        "if(copy.ownerDocument!==document || copy===p || copy.textContent!=='A & B')throw 1;"
        "try{parser.parseFromString('','text/plain')}catch(e){if(e instanceof TypeError)document.title='html'}"
        "try{parser.parseFromString('x'.repeat(65537),'text/html')}catch(e){if(e instanceof RangeError)document.title+=' bounded'}"
        "</script>",NULL);
    contains(s,"<title>html bounded</title>");
    contains(s,"<main><p>A &amp; B</p></main>");
    CHECK(!strstr(script_html(s,NULL),"<button") && !script_active(s));
    script_free(s);
}

static void preview(void) {
    const char html[]="<body><iframe src=plain></iframe><iframe sandbox='allow-same-origin allow-scripts' src=app></iframe>"
        "<iframe sandbox=allow-same-origin srcdoc='inline' src=other></iframe>"
        "<iframe id=preview sandbox=allow-same-origin src=card></iframe>"
        "<iframe id=text sandbox=allow-same-origin src=notes></iframe>"
        "<script>const frame=document.getElementById('preview');let ran=0;"
        "frame.onload=()=>{const d=frame.contentDocument;"
        "if(frame.contentWindow===null && d.defaultView===null && d.URL===location.origin+'/card' && "
        "d.querySelector('p').ownerDocument===d){d.querySelector('b').textContent='A & B';document.title='frame'}};"
        "window.onload=()=>{if(!ran && document.getElementById('text').contentDocument===null)document.title+=' page'}"
        "</script></body>";
    const char child[]="<body><script>ran++</script><style>p{color:red}</style>"
        "<p id=note onclick='ran++'>Read <b>draft</b> <a href='/more'>more</a></p>"
        "<input value=draft><img src=cover><span hidden>hidden</span>"
        "<iframe sandbox=allow-same-origin src=extra></iframe></body>";
    const WCHAR card[]=L"https://localhost/card",notes[]=L"https://localhost/notes";
    Script *s=script_open_at(html,sizeof html-1,NULL,0,L"https://localhost/editor",NULL);
    CHECK(s && script_request(s) && !wcscmp(script_request(s),card) && !script_body(s));
    CHECK(!strstr(script_html(s,NULL),"<title>"));
    script_consumed(s);
    CHECK(script_response(s,200,child,sizeof child-1,card,L"text/html; charset=utf-8"));
    contains(s,"<title>frame</title>");
    contains(s,"<body><p>Read <b>A &amp; B</b> more</p></body>");
    CHECK(script_request(s) && !wcscmp(script_request(s),notes) && !script_body(s));
    CHECK(script_response(s,200,child,sizeof child-1,notes,L"text/plain"));
    contains(s,"<title>frame page</title>");
    contains(s,"<body><p>Read <b>A &amp; B</b> more</p></body>");
    CHECK(!script_request(s) && !script_active(s));
    script_free(s);
}

static void form_data(void) {
    const char html[]="<form><input name=title value=Draft></form><script>const data=new FormData();let rejected=0;"
        "try{new FormData(document.forms[0])}catch(e){if(e instanceof TypeError)rejected++}"
        "try{data.append('file',{})}catch(e){if(e instanceof TypeError)rejected++}"
        "try{data.append('file','text','note.txt')}catch(e){if(e instanceof TypeError)rejected++}"
        "data.append('tag','café & tea');data.append('page',1);data.append('tag','a+b');"
        "data.append('page',3);data.set('page',2);"
        "try{data.set('page',{})}catch(e){if(e instanceof TypeError)rejected++}"
        "try{data.set('page','text','note.txt')}catch(e){if(e instanceof TypeError)rejected++}"
        "try{data.set('file',{})}catch(e){if(e instanceof TypeError)rejected++}"
        "if(rejected!==6 || data.has('file') || data.getAll('tag').join()!=='café & tea,a+b' || data.get('page')!=='2')throw 1;"
        "fetch('save',{method:'POST',body:data}).then(r=>r.text()).then(text=>document.title=text);"
        "data.set('tag','later');data.delete('page')</script>";
    const WCHAR save[]=L"https://localhost/notes/save";
    Script *s=script_open_at(html,sizeof html-1,NULL,0,L"https://localhost/notes/edit",NULL);
    CHECK(s && script_request(s) && !wcscmp(script_request(s),save));
    CHECK(script_body(s) && !strcmp(script_body(s),"tag=caf%C3%A9+%26+tea&page=2&tag=a%2Bb"));
    CHECK(script_response(s,200,"saved",5,save,L"text/plain"));
    contains(s,"<title>saved</title>");
    CHECK(!script_body(s) && !script_request(s) && !script_active(s));
    script_free(s);
}

static void multiline(void) {
    Script *s=open_page("<textarea>Draft</textarea><script>const t=document.querySelector('textarea');let log='';"
        "t.oninput=()=>log+='i';t.onchange=()=>log+='c';t.onkeydown=()=>log+='bad';"
        "t.onkeyup=e=>{const n=t.value.length;log+='k';if(e.key!=='Enter' && e.which===0 && t.selectionStart===n && "
        "t.selectionEnd===n && t.defaultValue==='Draft' && !t.value.includes('\\r'))"
        "document.title=[log,n,t.value.split('\\n').length].join(':')}"
        "</script>",NULL);
    char id[32],title[64];
    const char *p=strstr(script_html(s,NULL),"data-brisa-input=");
    CHECK(p && sscanf(p,"data-brisa-input=\"%31[0-9]\"",id)==1);
    WCHAR text[SCRIPT_TEXT+1];
    wmemset(text,L'x',SCRIPT_TEXT);
    wmemcpy(text,L"A\r\n<&>\r",7);
    int lines=3;
    for (int i=64;i<SCRIPT_TEXT-2;i+=64) { text[i]=L'\n'; lines++; }
    text[SCRIPT_TEXT-2]=L'ñ'; text[SCRIPT_TEXT]=0;
    script_consumed(s);
    CHECK(!script_input(s,id,text) && !script_html(s,NULL) && script_active(s));
    text[SCRIPT_TEXT-1]=0; /* Largest accepted UTF-16 edit, before CRLF normalization. */
    CHECK(script_input(s,id,text));
    snprintf(title,sizeof title,"<title>ick:%d:%d</title>",SCRIPT_TEXT-2,lines);
    contains(s,title); contains(s,">A\n&lt;&amp;&gt;\nxxx"); contains(s,"xxxñ</textarea>");
    script_consumed(s);
    wmemcpy(text+1,L"A\n<&>\n",6);
    CHECK(!script_input(s,id,text+1) && !script_html(s,NULL));
    CHECK(script_input(s,id,L"")); contains(s,"<title>ickick:0:1</title>");
    script_free(s);
}

int main(void) {
    forms();
    interactions();
    scroll_requests(); geometry(); intersections(); media_queries();
    inert_parser(); preview(); form_data(); multiline();
    inputs(); dom(); raw_data(); selectors(); nodes(); clicks(); timers(); lifecycle(); errors(); web(); components(); modules(); limits();
#ifdef TEST_JS_MODULE
    CHECK(!GetModuleHandleW(L"brisa-js.dll"));
    Script *one=open_page("<script>document.title='one'</script>",NULL);
    Script *two=open_page("<button id=b onclick='document.title=2'>two</button>",NULL);
    CHECK(!script_open(NULL,0,NULL,0));
    script_free(one);
    CHECK(GetModuleHandleW(L"brisa-js.dll") && script_click(two,"b"));
    contains(two,"<title>2</title>");
    script_free(two);
    CHECK(!GetModuleHandleW(L"brisa-js.dll"));
    puts("Brisa JS DLL: OK");
#endif
    puts("Brisa scripts: OK");
    return 0;
}
