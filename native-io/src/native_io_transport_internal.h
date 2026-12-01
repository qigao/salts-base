#ifndef SALTS_NATIVE_IO_TRANSPORT_INTERNAL_H
#define SALTS_NATIVE_IO_TRANSPORT_INTERNAL_H

#include <native_io_transport.h>

static inline void native_io_transport_reset(native_io_transport *transport) {
  if (transport == NULL) return;
  *transport = (native_io_transport){.native_handle = UINTPTR_MAX,
                                     .write_native_handle = UINTPTR_MAX,
                                     .resource_kind = NATIVE_IO_TRANSPORT_RESOURCE_NONE};
}

#endif /* SALTS_NATIVE_IO_TRANSPORT_INTERNAL_H */
