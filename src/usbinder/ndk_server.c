// ndk_server.c —— 真实 AIDL 服务端（libbinder_ndk），注册 demo.ndk
// 说明：NDK 的 sysroot 不提供 binder_manager.h，AServiceManager_* 这里手动声明，
//       链接时直接用设备上拉下来的 /system/lib64/libbinder_ndk.so。
#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

// AParcel_readString 需要一个分配回调
struct strbuf { char* buf; int32_t cap; };
static bool str_alloc(void* data, int32_t size, char** out) {
    struct strbuf* sb = (struct strbuf*)data;
    if (size < 0 || size > sb->cap) return false;
    *out = sb->buf;
    return true;
}

extern binder_status_t AServiceManager_addService(AIBinder* binder, const char* instance);
extern void ABinderProcess_joinThreadPool(void);   // binder_process.h 也不在 NDK sysroot 里

static void* on_create(void* args) { (void)args; return NULL; }
static void on_destroy(void* userData) { (void)userData; }

static binder_status_t on_transact(AIBinder* binder, transaction_code_t code,
                                   const AParcel* in, AParcel* out) {
    (void)binder;
    printf("ndk server: transact code=%u\n", (unsigned)code);
    fflush(stdout);

    char buf[256] = {0};
    struct strbuf sb = { buf, (int32_t)sizeof(buf) };
    if (AParcel_readString(in, &sb, str_alloc) != STATUS_OK) {
        AParcel_writeString(out, "read-fail", 9);
        return STATUS_OK;
    }

    char reply[300];
    int n = snprintf(reply, sizeof(reply), "ndk-echo:%s", buf);
    AParcel_writeString(out, reply, n);
    return STATUS_OK;
}

int main(void) {
    AIBinder_Class* clazz = AIBinder_Class_define("demo.ndk", on_create, on_destroy, on_transact);
    if (!clazz) { printf("class define failed\n"); return 1; }
    AIBinder* svc = AIBinder_new(clazz, NULL);
    if (!svc) { printf("AIBinder_new failed\n"); return 1; }

    binder_status_t st = AServiceManager_addService(svc, "demo.ndk");
    printf("addService(demo.ndk) status=%d\n", (int)st);
    fflush(stdout);
    if (st != STATUS_OK) return 2;

    printf("ndk server ready pid=%d\n", (int)getpid());
    fflush(stdout);
    ABinderProcess_joinThreadPool();
    return 0;
}
