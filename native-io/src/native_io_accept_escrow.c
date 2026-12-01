#include "native_io_accept_escrow.h"
#include "native_io_internal.h"

#include <core/error_codes.h>

#include <stdlib.h>
#include <string.h>

static bool request_equal(native_io_request left, native_io_request right) {
    return left.slot == right.slot && left.generation == right.generation;
}

static bool endpoint_equal(native_io_endpoint left, native_io_endpoint right) {
    return left.slot == right.slot && left.generation == right.generation;
}

static native_io_accept_escrow_entry *find_entry(
    native_io_accept_escrow *escrow,
    native_io_request request) {
    if (escrow == NULL || escrow->entries == NULL)
        return NULL;

    for (size_t index = 0u; index < escrow->capacity; ++index) {
        native_io_accept_escrow_entry *entry = &escrow->entries[index];
        if (entry->live && request_equal(entry->request, request))
            return entry;
    }
    return NULL;
}

static native_io_accept_escrow_entry *find_free(
    native_io_accept_escrow *escrow) {
    if (escrow == NULL || escrow->entries == NULL)
        return NULL;

    for (size_t index = 0u; index < escrow->capacity; ++index) {
        if (!escrow->entries[index].live)
            return &escrow->entries[index];
    }
    return NULL;
}

static void clear_entry(
    native_io_accept_escrow *escrow,
    native_io_accept_escrow_entry *entry) {
    if (escrow == NULL || entry == NULL || !entry->live)
        return;

    memset(entry, 0, sizeof(*entry));
    entry->transport = UINTPTR_MAX;
    if (escrow->live_count != 0u)
        --escrow->live_count;
}

int native_io_accept_escrow_init(
    native_io_accept_escrow *escrow,
    size_t capacity,
    native_io_accept_escrow_retire_fn retire,
    void *retire_context) {
    if (escrow == NULL || capacity == 0u ||
        retire == NULL || escrow->entries != NULL)
        return SALTS_EINVAL;
    if (!native_io_array_fits(capacity, sizeof(*escrow->entries)))
        return SALTS_ERANGE;

    escrow->entries = (native_io_accept_escrow_entry *)
        calloc(capacity, sizeof(*escrow->entries));
    if (escrow->entries == NULL)
        return SALTS_ENOMEM;

    for (size_t index = 0u; index < capacity; ++index)
        escrow->entries[index].transport = UINTPTR_MAX;

    escrow->capacity = capacity;
    escrow->live_count = 0u;
    escrow->retire = retire;
    escrow->retire_context = retire_context;
    return SALTS_OK;
}

int native_io_accept_escrow_publish(
    native_io_accept_escrow *escrow,
    native_io_request request,
    native_io_endpoint listener,
    uintptr_t transport) {
    native_io_accept_escrow_entry *entry;

    if (escrow == NULL || escrow->entries == NULL ||
        escrow->retire == NULL ||
        !native_io_request_valid(request) ||
        !native_io_endpoint_valid(listener) ||
        transport == UINTPTR_MAX)
        return SALTS_EINVAL;
    if (find_entry(escrow, request) != NULL)
        return SALTS_EALREADY;
    if (escrow->live_count >= escrow->capacity)
        return SALTS_ENOBUFS;

    entry = find_free(escrow);
    if (entry == NULL)
        return SALTS_EPROTO;

    entry->request = request;
    entry->listener = listener;
    entry->transport = transport;
    entry->live = true;
    ++escrow->live_count;
    return SALTS_OK;
}

int native_io_accept_escrow_take(
    native_io_accept_escrow *escrow,
    native_io_request request,
    native_io_endpoint *out_listener,
    uintptr_t *out_transport) {
    native_io_accept_escrow_entry *entry;

    if (out_listener != NULL)
        *out_listener = (native_io_endpoint){0};
    if (out_transport != NULL)
        *out_transport = UINTPTR_MAX;
    if (escrow == NULL || out_transport == NULL ||
        !native_io_request_valid(request))
        return SALTS_EINVAL;

    entry = find_entry(escrow, request);
    if (entry == NULL)
        return SALTS_ENOENT;
    if (entry->transport == UINTPTR_MAX)
        return SALTS_EPROTO;

    if (out_listener != NULL)
        *out_listener = entry->listener;
    *out_transport = entry->transport;
    clear_entry(escrow, entry);
    return SALTS_OK;
}

int native_io_accept_escrow_discard(
    native_io_accept_escrow *escrow,
    native_io_request request) {
    native_io_accept_escrow_entry *entry;
    native_io_endpoint listener;
    uintptr_t transport;

    if (escrow == NULL || escrow->retire == NULL ||
        !native_io_request_valid(request))
        return SALTS_EINVAL;

    entry = find_entry(escrow, request);
    if (entry == NULL)
        return SALTS_ENOENT;

    listener = entry->listener;
    transport = entry->transport;
    clear_entry(escrow, entry);
    return escrow->retire(escrow->retire_context, listener, transport);
}

int native_io_accept_escrow_discard_listener(
    native_io_accept_escrow *escrow,
    native_io_endpoint listener) {
    int first_status = SALTS_OK;

    if (escrow == NULL || escrow->retire == NULL ||
        !native_io_endpoint_valid(listener))
        return SALTS_EINVAL;
    if (escrow->entries == NULL)
        return SALTS_OK;

    for (size_t index = 0u; index < escrow->capacity; ++index) {
        native_io_accept_escrow_entry *entry = &escrow->entries[index];
        native_io_endpoint entry_listener;
        uintptr_t transport;
        int status;

        if (!entry->live || !endpoint_equal(entry->listener, listener))
            continue;

        entry_listener = entry->listener;
        transport = entry->transport;
        clear_entry(escrow, entry);
        status = escrow->retire(escrow->retire_context, entry_listener, transport);
        if (first_status == SALTS_OK && status != SALTS_OK)
            first_status = status;
    }
    return first_status;
}

int native_io_accept_escrow_destroy(
    native_io_accept_escrow *escrow) {
    int first_status = SALTS_OK;

    if (escrow == NULL)
        return SALTS_EINVAL;
    if (escrow->entries == NULL) {
        memset(escrow, 0, sizeof(*escrow));
        return SALTS_OK;
    }
    if (escrow->retire == NULL)
        return SALTS_EINVAL;

    for (size_t index = 0u; index < escrow->capacity; ++index) {
        native_io_accept_escrow_entry *entry = &escrow->entries[index];
        int status;

        if (!entry->live)
            continue;

        status = escrow->retire(
            escrow->retire_context, entry->listener, entry->transport);
        if (first_status == SALTS_OK && status != SALTS_OK)
            first_status = status;
        clear_entry(escrow, entry);
    }

    free(escrow->entries);
    memset(escrow, 0, sizeof(*escrow));
    return first_status;
}
