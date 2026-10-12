// Part of aid the Artificial intelligence Daemon
// ai_retry.c
// functions handling AI retry handling
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#include "ai_retry.h"
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <json-c/json.h>

int aid_retry_transient(long c,const char *b) {
    if (c==0 || c==408 || c==409 || c==425 || c==429 || (c>=500&&c<=599)) {
        return 1;
    }

    if (b&&(strcasestr(b,"rate limit") || strcasestr(b,"too many requests") || strcasestr(b,"temporarily unavailable") || strcasestr(b,"overloaded"))) {
        return 1;
    }
    return 0;
}

double aid_retry_delay(const char *b,double fallback){
    if (b) {
        struct json_object *r = json_tokener_parse(b);

        if (r) {
            struct json_object *x=NULL;
            if(json_object_object_get_ex(r,"retry_after",&x) && json_object_is_type(x,json_type_double)) {
                double v = json_object_get_double(x);
                json_object_put(r);
                return v;
            } 

            json_object_put(r);
        }

    }
    return fallback;
}

char *aid_retry_execute(DaemonContext *d,AidHttpAttempt fn,const char *payload,void *ud,long *code) {
    int attempts=d->retry.enabled ? (d->retry.max_retries+1>1?d->retry.max_retries+1:1) : 1;
    char *raw=NULL;
    long c=0;
    for(int i=0;i<attempts;i++) {
        raw=fn(payload,&c,ud);
        if (!aid_retry_transient(c,raw) || i==attempts-1) {
            break;
        }
        
        d->retry.total_retries++;
        double delay = aid_retry_delay(raw,d->retry.delay_sec*(1<<(i<4?i:4)));
        sleep((unsigned int)(delay<60.0?delay:60.0));
        free(raw);
        raw=NULL;
    }
    
    if (code) {
        *code=c;
    }
    return raw;
}
