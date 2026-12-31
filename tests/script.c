/* Standalone: gcc -Os -std=c11 tests/script.c script.c dist/quickjs.o -lbcrypt -o <scratch>/checkbox.exe */
#include "../script.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr,"%s:%d: %s\n",__FILE__,__LINE__,#expr); exit(EXIT_FAILURE); \
} } while (0)

static Script *page(const char *html) {
    Script *s=script_open(html,(int)strlen(html),NULL,0);
    CHECK(s && script_html(s,NULL));
    return s;
}

int main(void) {
    /* A change listener alone must keep an anonymous checkbox reachable. */
    Script *s=page("<input type=CHECKBOX><script>const box=document.querySelector('input');"
        "box.addEventListener('change',e=>document.title=e.target.value+':'+box.checked)"
        "</script>");
    char key[100];
    const char *p=strstr(script_html(s,NULL),"data-brisa-click=\"");
    CHECK(p && sscanf(p,"data-brisa-click=\"%99[a-zA-Z0-9_-]\"",key)==1 && !strncmp(key,"brisa-",6));
    script_consumed(s);
    CHECK(script_click(s,key));
    CHECK(strstr(script_html(s,NULL),"<title>on:true</title>"));
    CHECK(strstr(script_html(s,NULL)," checked=\"\""));
    script_consumed(s);
    CHECK(script_click(s,key));
    CHECK(strstr(script_html(s,NULL),"<title>on:false</title>"));
    CHECK(!strstr(script_html(s,NULL)," checked="));
    script_free(s);

    s=page("<input id=b type=checkbox checked onclick=\"document.title='click:'+this.checked\" "
        "oninput=\"document.title+=':'+event.type\" onchange=\"document.title+=':'+this.name+this.value\">"
        "<script>const b=document.querySelector('#b'); b.name='n'; b.value=7;"
        "b.addEventListener('input',()=>document.title+=':listener');"
        "document.addEventListener('change',e=>document.title+=':'+e.target.type)</script>");
    CHECK(script_click(s,"b"));
    CHECK(strstr(script_html(s,NULL),"<title>click:false:input:listener:n7:checkbox</title>"));
    CHECK(!strstr(script_html(s,NULL)," checked="));
    script_free(s);

    s=page("<input id=a type=checkbox checked=checked onclick='return false' oninput='document.title=1'>"
        "<input id=b type=checkbox onchange='document.title=2'><script>"
        "document.querySelector('#b').addEventListener('click',e=>e.preventDefault())</script>");
    CHECK(!script_click(s,"a") && !script_click(s,"b") && script_active(s));
    script_free(s);

    s=page("<input type=checkbox><input id=b disabled type=checkbox onchange='document.title=1'>"
        "<button id=c onclick='document.title=2'>go</button><script>"
        "const c=document.querySelector('#c'); c.disabled=true; c.click(); document.querySelector('#b').click();"
        "const a=document.querySelector('input'); a.checked=true; a.click();</script>");
    CHECK(!script_active(s) && !script_click(s,"b") && !script_click(s,"c"));
    CHECK(!strstr(script_html(s,NULL),"data-brisa-click") && !strstr(script_html(s,NULL),"<title>"));
    CHECK(!strstr(script_html(s,NULL)," checked="));
    script_free(s);

    s=page("<input id=x><script>const x=document.querySelector('input'); x.type='checkbox';"
        "setTimeout(()=>x.oninput=()=>{x.oninput=null},0)</script>");
    CHECK(!strstr(script_html(s,NULL),"data-brisa-click") && script_tick(s));
    CHECK(script_click(s,"x") && !script_active(s));
    CHECK(strstr(script_html(s,NULL)," checked=\"\"") && !strstr(script_html(s,NULL),"data-brisa-click"));
    script_free(s);
    s=page("<input id=only type=checkbox onchange='document.title=this.checked'>");
    CHECK(script_click(s,"only") && strstr(script_html(s,NULL),"<title>true</title>"));
    script_free(s);
    s=page("<form><input id=box type=checkbox></form><script>const b=document.querySelector('#box');"
           "b.required=true; document.addEventListener('change',e=>document.title=e.target.checked)</script>");
    CHECK(strstr(script_html(s,NULL)," required=\"\""));
    CHECK(script_click(s,"box") && strstr(script_html(s,NULL),"<title>true</title>"));
    script_free(s);
    s=page("<input type=password onchange='document.title=1'><input disabled oninput='document.title=2'>"
           "<form><input onchange='document.title=3'></form><input readonly oninput='document.title=4'>"
           "<fieldset disabled><input></fieldset><input form=a><input id=ro>"
           "<input id=real data-brisa-input=999><script>let calls='';document.getElementById('ro').readOnly=true;"
           "document.addEventListener('input',e=>calls+='I');"
           "document.addEventListener('change',e=>{document.title=calls+'C:'+e.target.value})</script>");
    const char *field=strstr(script_html(s,NULL),"data-brisa-input=\"");
    CHECK(field && !strstr(field+1,"data-brisa-input") && sscanf(field,"data-brisa-input=\"%10[0-9]\"",key)==1);
    CHECK(strcmp(key,"999") && !script_input(s,"999",L"test"));
    CHECK(script_input(s,key,L"Café <&>") && strstr(script_html(s,NULL),"<title>IC:Café &lt;&amp;&gt;</title>"));
    CHECK(!script_input(s,key,L"Café <&>") && script_input(s,key,L""));
    CHECK(strstr(script_html(s,NULL),"<title>IIC:</title>"));
    script_free(s);
    puts("Brisa checkbox clicks and standalone text input: OK");
    return 0;
}
