// 最小探针：AParcel_create 返回 AParcel*（不是 status）
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <stdio.h>

int main(void) {
    AParcel* p = AParcel_create();
    printf("AParcel_create ptr=%p\n", (void*)p);
    if (p) {
        binder_status_t w = AParcel_writeString(p, "hello", 5);
        printf("AParcel_writeString st=%d\n", (int)w);
    }
    return 0;
}
