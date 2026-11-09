#ifndef EBE_EXTENSION_H
#define EBE_EXTENSION_H

#include "ebe_c_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Name of the symbol every extension must export. */
#define EBE_EXTENSION_INIT_SYMBOL "ebe_extension_init"

/*
 * Extension entry point.
 *
 * `bus` is the host bus. There is no context: an extension resolves the events it needs by name through the
 * C API (see ebe_find_event()), using the names documented by the host. The host calls this once after
 * loading the extension and keeps the extension loaded until the bus is destroyed.
 */
typedef ebe_status(EBE_CALL* ebe_extension_init_fn)(ebe_bus* bus);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif /* EBE_EXTENSION_H */
