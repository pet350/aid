// Part of aid the Artificial intelligence Daemon
// openai.c
// Functions for handling OpenAI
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

#include "openai.h"
#include "ai_retry.h"
#include "logging.h"

static char *asprintf_wrap(const char *format, ...) { va_list argument_list; va_start(argument_list,format); char *s=NULL; if(vasprintf(&s,format,argument_list)<0)s=NULL; va_end(argument_list); return s; }

static size_t write_response_callback(void *p, size_t s, size_t n, void *u) {
    Mem *response_buffer = u;
    size_t bytes_received = s*n
    ;char *resized_buffer=realloc(response_buffer->mem,response_buffer->len+bytes_received+1);
    if (!resized_buffer) return 0;
    response_buffer->mem=resized_buffer;
    memcpy(response_buffer->mem+response_buffer->len,p,bytes_received);
    response_buffer->len+=bytes_received;
    response_buffer->mem[response_buffer->len] = 0;
    return bytes_received;
}

static char *attempt(const char *payload,long *code,void *u) {
    Req*r = u;
    CURL *c = curl_easy_init();

    if (!c) return NULL;
    char *initial_buffer = malloc(1);
    if (!initial_buffer) {
        curl_easy_cleanup(c);
        return NULL;
    }

    Mem response_buffer = {initial_buffer,0};
    response_buffer.mem[0] = 0;
    struct curl_slist *request_headers = NULL;
    char *authorization_header = NULL;

    if(r->d->provider.auth_header&&*r->d->provider.auth_header) { 
        authorization_header = asprintf_wrap("%s: %s %s", 
            r->d->provider.auth_header, 
            r->d->provider.auth_scheme && *r->d->provider.auth_scheme ? 
            r->d->provider.auth_scheme: "Bearer", 
            r->d->provider.api_key ? r->d->provider.api_key:"" );
        request_headers=curl_slist_append(request_headers,authorization_header);
    } else {
        authorization_header = asprintf_wrap("Authorization: Bearer %s",
            r->d->provider.api_key ?
            r->d->provider.api_key:"");
        request_headers=curl_slist_append(request_headers,authorization_header);
    }

    request_headers=curl_slist_append(request_headers,"Content-Type: application/json");
    curl_easy_setopt(c,CURLOPT_URL,r->url);
    curl_easy_setopt(c,CURLOPT_POSTFIELDS,payload);
    curl_easy_setopt(c,CURLOPT_HTTPHEADER,request_headers);
    curl_easy_setopt(c,CURLOPT_WRITEFUNCTION,write_response_callback);
    curl_easy_setopt(c,CURLOPT_WRITEDATA,&response_buffer);
    curl_easy_setopt(c,CURLOPT_CONNECTTIMEOUT,10L);
    curl_easy_setopt(c,CURLOPT_TIMEOUT,120L);

    CURLcode curl_result=curl_easy_perform(c);
    long response_status = 0;
    curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,&response_status);
    if (curl_result!=CURLE_OK) {
        response_status = 0;
        aid_log(r->d,"curl: %s",curl_easy_strerror(curl_result));
     }

     *code=response_status;
    curl_slist_free_all(request_headers);
    free(authorization_header);
    curl_easy_cleanup(c);

    return response_buffer.mem;
}


char *aid_openai_send(DaemonContext*d,const char*prompt,long*http_code) {
    if(!d->provider.api_key||!*d->provider.api_key) {
        daemon_context_error(d,"provider API key is empty");
        return NULL;
    }

    char *request_url=asprintf_wrap("%s/%s",d->provider.base_url,d->provider.endpoint);
    struct json_object *request_object=json_object_new_object();

    json_object_object_add(request_object,"model",json_object_new_string(d->provider.model));

    struct json_object*messages_array=json_object_new_array();
    struct json_object*system_message=json_object_new_object();

    json_object_object_add(system_message,"role",json_object_new_string("system"));
    json_object_object_add(system_message,"content",json_object_new_string("You are a helpful AI assistant."));
    json_object_array_add(messages_array,system_message);

    struct json_object*user_message=json_object_new_object();

    json_object_object_add(user_message,"role",json_object_new_string("user"));
    json_object_object_add(user_message,"content",json_object_new_string(prompt));
    json_object_array_add(messages_array,user_message);json_object_object_add(request_object,"messages",messages_array);

    const char*p=json_object_to_json_string(request_object);Req r={d,request_url};
    long c=0;char*response_text=aid_retry_execute(d,attempt,p,&r,&c);

    if(http_code) {
        *http_code=c;
    }

    json_object_put(request_object);

    free(request_url);
    return response_text;
}
