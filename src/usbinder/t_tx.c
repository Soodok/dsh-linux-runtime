// 探针：手工构造 AIDL 事务的几种布局，看哪种能让 AIBinder_transact 返回 0
#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <stdio.h>
#include <string.h>

extern AIBinder* AServiceManager_getService(const char* instance);

static void try_tx(AIBinder* b, const char* tag, int variant) {
    AParcel* in = AParcel_create();
    if (!in) { printf("%s: parcel null\n", tag); return; }
    switch (variant) {
    case 0:  // interface token + strict 0 + string
        AParcel_writeString(in, "android.os.IActivityManager", 27);
        AParcel_writeInt32(in, 0);
        AParcel_writeString(in, "hello", 5);
        break;
    case 1:  // strict 0 + token + string
        AParcel_writeInt32(in, 0);
        AParcel_writeString(in, "android.os.IActivityManager", 27);
        AParcel_writeString(in, "hello", 5);
        break;
    case 2:  // token + string
        AParcel_writeString(in, "android.os.IActivityManager", 27);
        AParcel_writeString(in, "hello", 5);
        break;
    case 3:  // empty
        break;
    }
    AParcel* out = NULL;
    binder_status_t st = AIBinder_transact(b, 1, &in, &out, 0);
    printf("%s (variant %d): st=%d out=%p\n", tag, variant, (int)st, (void*)out);
}

int main(void) {
    AIBinder* b = AServiceManager_getService("activity");
    if (!b) { printf("no activity service\n"); return 1; }
    for (int v = 0; v < 4; v++) try_tx(b, "activity", v);
    return 0;
}
