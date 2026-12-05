// prop_shim.c —— 单独的属性接管库（只给 getprop 类测试用）
// 为什么不放进 libbinder_shim.so：service/list 这类工具启动时会读真实属性，
// 全局覆盖 find/foreach 会让它们拿不到真属性而卡死（实测 service list 超时）。
#include "usbinder.h"
#include <string.h>
#include <unistd.h>

// ===== 属性服务（P2）=====
// 真机上属性是 /dev/__properties__ 里的一块共享内存；这里先用最轻的办法：
// 在 libc 层接管 __system_property_get，把 demo.* 交给我们自己的表，
// 其余名字回空（只对 preload 的进程生效，不影响系统）。
static const char *ub_fake_prop(const char *name) {
    if (!name) return NULL;
    if (strncmp(name, "demo.", 5) == 0) return "usbinder-ok";
    if (strcmp(name, "ro.demo.binder") == 0) return "usbinder-ok";
    return NULL;
}

// getprop 实际走 find + read_callback（base::GetProperty），所以两个都要接。
static char g_prop_stub[128];
static char g_prop_name_buf[64];
static char g_prop_val_buf[64];

const void *__system_property_find(const char *name) {
    const char *v = ub_fake_prop(name);
    if (!v) return NULL;
    strncpy(g_prop_name_buf, name, sizeof(g_prop_name_buf) - 1);
    strncpy(g_prop_val_buf, v, sizeof(g_prop_val_buf) - 1);
    return g_prop_stub;
}

void __system_property_read_callback(const void *pi,
        void (*callback)(void *, const char *, const char *, unsigned),
        void *cookie) {
    if (pi == (const void *)g_prop_stub && callback)
        callback(cookie, g_prop_name_buf, g_prop_val_buf, 0);
}

void __system_property_foreach(void (*propfn)(const void *, void *), void *cookie) {
    strncpy(g_prop_name_buf, "demo.prop", sizeof(g_prop_name_buf) - 1);
    strncpy(g_prop_val_buf, "usbinder-ok", sizeof(g_prop_val_buf) - 1);
    if (propfn) propfn(g_prop_stub, cookie);
}

int __system_property_get(const char *name, char *value) {
    const char *v = ub_fake_prop(name);
    if (!v) { if (value) value[0] = 0; return 0; }
    size_t n = strlen(v);
    if (value) memcpy(value, v, n + 1);
    return (int)n;
}


