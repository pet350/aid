// Part of aid the Artificial intelligence Daemon
// gemini.c
// functions for handling Gemini specific AI
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <curl/curl.h>
#include <json-c/json.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdio.h>

#include "gemini.h"
#include "ai_retry.h"
#include "logging.h"

static char *asprintf_wrap(const char *fmt, ...) { 
    va_list ap; 
    va_start(ap,fmt); 
    char *s=NULL; 

    if(vasprintf(&s, fmt, ap) < 0) {
        s = NULL;
    } 

    va_end(ap); 
    return s; 
}

static size_t cb(void *p, size_t s, size_t n, void*u) {
    Mem *m=u;
    size_t z = s*n;
    char *q = realloc(m->mem,m->len+z+1);

    if(!q) return 0;

    m->mem=q;
    memcpy(m->mem+m->len,p,z);
    m->len+=z;
    m->mem[m->len]=0;
    return z;
}

static char *attempt(const char *payload, long *code,void*u) {
    Req *r=u;
    CURL *c=curl_easy_init();

    if (!c) return NULL;
    char *initial_buffer=malloc(1);
    if(!initial_buffer) {
        curl_easy_cleanup(c);
        return NULL;
    }

    Mem m = {initial_buffer,0};
    m.mem[0]=0;
    struct curl_slist *h=curl_slist_append(NULL,"Content-Type: application/json");
    curl_easy_setopt(c,CURLOPT_URL,r->url);
    curl_easy_setopt(c,CURLOPT_POSTFIELDS,payload);
    curl_easy_setopt(c,CURLOPT_HTTPHEADER,h);
    curl_easy_setopt(c,CURLOPT_WRITEFUNCTION,cb);
    curl_easy_setopt(c,CURLOPT_WRITEDATA,&m);
    curl_easy_setopt(c,CURLOPT_CONNECTTIMEOUT,10L);
    curl_easy_setopt(c,CURLOPT_TIMEOUT,120L);

    CURLcode rc=curl_easy_perform(c);
    long hc = 0;

    curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,&hc);
    if (rc!=CURLE_OK) {
        hc=0;
        aid_log(r->d,"curl: %s",curl_easy_strerror(rc));
    }

    *code=hc;
    curl_slist_free_all(h);
    curl_easy_cleanup(c);

    return m.mem;
}

char *aid_gemini_send(DaemonContext*d,const char*prompt,long*http_code) {
    if ( !d->provider.api_key ||! *d->provider.api_key) {
        daemon_context_error(d,"Gemini API key is empty");
        return NULL;
    }

    const char *base=d->provider.base_url&&*d->provider.base_url?d->provider.base_url:"https://generativelanguage.googleapis.com/v1beta";

    char *url = asprintf_wrap("%s/models/%s:generateContent?key=%s",base,d->provider.model,d->provider.api_key);
    struct json_object *root=json_object_new_object();
    struct json_object*contents=json_object_new_array();
    struct json_object*content=json_object_new_object();
    json_object_object_add(content,"role",json_object_new_string("user"));
    struct json_object*parts=json_object_new_array();
    struct json_object*part=json_object_new_object();
    json_object_object_add(part,"text",json_object_new_string(prompt));
    json_object_array_add(parts,part);
    json_object_object_add(content,"parts",parts);
    json_object_array_add(contents,content);
    json_object_object_add(root,"contents",contents);
    const char *p = json_object_to_json_string(root);
    Req r = {d,url};
    long c=0;
    char *raw = aid_retry_execute(d,attempt,p,&r,&c);
    if (http_code) *http_code=c;
    json_object_put(root);
    free(url);
    return raw;
}
