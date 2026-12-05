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

struct strbuf { char* buf; int32_t cap; };
static bool str_alloc(void* data, int32_t size, char** out) {
    struct strbuf* sb = (struct strbuf*)data;
    if (size < 0 || size > sb->cap) return false;
    *out = sb->buf;
    return true;
}

int main(int argc, char** argv) {
    const char* name = argc > 1 ? argv[1] : "demo.ndk";
    const char* msg  = argc > 2 ? argv[2] : "hello-ndk";

    printf("waiting for %s ...\n", name);
    fflush(stdout);
    AIBinder* b = svc_wait(name);
    if (!b) { printf("service %s NOT FOUND\n", name); return 2; }
    printf("found service, transacting\n");
    fflush(stdout);

    printf("step1 prepare transaction\n"); fflush(stdout);
    AParcel* in = NULL;
    AParcel* out = NULL;
    binder_status_t pst = AIBinder_prepareTransaction(b, &in);
    if (pst != STATUS_OK || !in) { printf("prepare failed st=%d\n", (int)pst); return 3; }
    AParcel_writeString(in, msg, (int32_t)strlen(msg));

    printf("step2 transact\n"); fflush(stdout);
    binder_status_t st = AIBinder_transact(b, 1, &in, &out, 0);
    printf("step3 returned\n"); fflush(stdout);
    printf("transact status=%d\n", (int)st);
    if (st == STATUS_OK && out) {
        char buf[512] = {0};
        struct strbuf sb = { buf, (int32_t)sizeof(buf) };
        if (AParcel_readString(out, &sb, str_alloc) == STATUS_OK) printf("reply=%s\n", buf);
        else printf("reply read failed\n");
    }
    return st == STATUS_OK ? 0 : 4;
}
