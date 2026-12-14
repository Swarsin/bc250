/* Inspect the actual ABI's allocation and row counts without a model. */
#include <stdbool.h>
#include <stdint.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cache/q36_qwen4_cache.inc"

int main(void) {
    for (unsigned mb=64;mb<=256;mb*=2) {
        size_t budget=(size_t)mb<<20;
        q36_q4_engram_cache *c=q36_q4_engram_cache_create(budget,136);
        if (!c) return 1;
        size_t per=sizeof(q36_q4_set)+136*Q4_WAYS;
        size_t allocated=sizeof(*c)+per*c->sets;
        if (allocated>budget || allocated+per<=budget) return 2;
        printf("%u MiB  %zu allocated bytes  %u rows\n",mb,allocated,c->sets*Q4_WAYS);
        uint8_t row[136],got[136];
        for (uint32_t i=0;i<100000;i++) {
            uint32_t id=i*2654435769u;
            memset(row,i,sizeof(row));
            q36_q4_engram_cache_access(c,id,row,true);
            if (!q36_q4_engram_cache_access(c,id,got,false) || memcmp(row,got,sizeof(row))) return 3;
        }
        q36_q4_engram_cache_free(c);
    }
}
