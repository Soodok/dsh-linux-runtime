// 探针：prepareTransaction 直接调用 vs dlsym 调用
#include <dlfcn.h>
#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <stdio.h>

static AIBinder* svc_get(const char* name) {
    static AIBinder* (*fn)(const char*);
    if (!fn) {
        void* h = dlopen("libbinder_ndk.so", RTLD_NOW);
        if (h) fn = (AIBinder* (*)(const char*))dlsym(h, "AServiceManager_getService");
    }
    return fn ? fn(name) : NULL;
}

int main(int argc, char** argv) {
    const char* name = argc > 1 ? argv[1] : "activity";
    AIBinder* b = svc_get(name);
    printf("getService(%s)=%p ping=%d\n", name, (void*)b, b ? (int)AIBinder_ping(b) : -1);
    if (!b) return 1;

    AParcel* in = NULL;
    binder_status_t st = AIBinder_prepareTransaction(b, &in);
    printf("direct prepare st=%d parcel=%p\n", (int)st, (void*)in);

    void* h = dlopen("libbinder_ndk.so", RTLD_NOW);
    void* sym = h ? dlsym(h, "AIBinder_prepareTransaction") : NULL;
    printf("dlsym=%p\n", sym);
    if (sym) {
        AParcel* in2 = NULL;
        binder_status_t s2 = ((binder_status_t (*)(AIBinder*, AParcel**))sym)(b, &in2);
        printf("dlsym prepare st=%d parcel=%p\n", (int)s2, (void*)in2);
    }
    return 0;
}
