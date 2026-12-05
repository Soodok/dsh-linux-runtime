#include <dlfcn.h>
#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <stdio.h>
#include <string.h>

// AServiceManager_* 不在 NDK 桩库里，运行时从平台 libbinder_ndk.so 取
static AIBinder* svc_get(const char* name) {
    static AIBinder* (*fn)(const char*);
    if (!fn) {
        void* h = dlopen("libbinder_ndk.so", RTLD_NOW);
        if (h) fn = (AIBinder* (*)(const char*))dlsym(h, "AServiceManager_getService");
    }
    return fn ? fn(name) : NULL;
}
static AIBinder* svc_wait(const char* name) {
    static AIBinder* (*fn)(const char*);
    if (!fn) {
        void* h = dlopen("libbinder_ndk.so", RTLD_NOW);
        if (h) fn = (AIBinder* (*)(const char*))dlsym(h, "AServiceManager_waitForService");
    }
    return fn ? fn(name) : NULL;
}

int main(int argc, char** argv) {
    const char* name = argc > 1 ? argv[1] : "activity";
    AIBinder* b = svc_get(name);
    printf("getService(%s) = %p\n", name, (void*)b);
    if (!b) return 1;
    printf("ping st=%d\n", (int)AIBinder_ping(b));
    AParcel* in = NULL;
    binder_status_t st = AIBinder_prepareTransaction(b, &in);
    printf("prepareTransaction st=%d parcel=%p\n", (int)st, (void*)in);
    if (st == STATUS_OK && in) {
        AParcel_writeString(in, "hello", 5);
        AParcel* out = NULL;
        binder_status_t t = AIBinder_transact(b, 1, &in, &out, 0);
        printf("transact st=%d out=%p\n", (int)t, (void*)out);
    }
    return 0;
}
