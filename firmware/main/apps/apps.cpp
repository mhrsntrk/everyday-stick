#include "apps.h"
#include "app.h"

// Each app file exposes a register function; keep this list in module order.
#define DECL(f) void f();
#define APPS(X) \
    X(memo_apps_register) X(notify_apps_register) X(wifi_apps_register) X(ble_apps_register) \
    X(ir_apps_register) X(glance_apps_register) X(utils_apps_register) X(grove_apps_register) \
    X(sys_apps_register)

APPS(DECL)

void apps_init() {
#define CALL(f) f();
    APPS(CALL)
}
