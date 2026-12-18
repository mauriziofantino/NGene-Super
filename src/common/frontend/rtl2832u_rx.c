/** @file rtl2832u_rx.c @brief Ordered bulk input for the native RTL2832U RX path. */
#ifdef _WIN32
#include <winsock2.h>
#endif
#include "common/frontend/rtl2832u_rx.h"
#include <stdlib.h>

typedef struct TNgRtlRx TNgRtlRx;

/** @brief One request and its completion state, owned by the event pump. */
typedef struct {
    TNgRtlRx *owner;             /**< Pump retaining storage through cancellation. */
    struct libusb_transfer *usb; /**< Preallocated bulk request. */
    int submitted;               /**< Nonzero while libusb owns the request. */
    int ready;                   /**< Nonzero after completion, before ordered publication. */
} TNgRtlRxSlot;

/** @brief Single-threaded USB state. The stop flag is the only external writer. */
struct TNgRtlRx {
    TNgIngress *ingress; /**< Producer side of the native ring. */
    TNgAtomicInt *stop;  /**< External cancellation request. */
    TNgRtlRxSlot *slots; /**< Circular list in submission order. */
    size_t count;        /**< Number of preallocated slots. */
    size_t next;         /**< Oldest unpublished request. */
    size_t pending;      /**< Number of callbacks still owed by libusb. */
    int draining;        /**< Nonzero once cancellation starts. */
    double startedAt;    /**< Host time immediately before endpoint activation. */
    int failure;         /**< First terminal result from the producer. */
};

/** @brief Submit one owned slot and track the callback owed on success. */
static int Submit(TNgRtlRxSlot *slot)
{
    int result = libusb_submit_transfer(slot->usb);
    if (result == LIBUSB_SUCCESS) {
        slot->submitted = 1;
        ++slot->owner->pending;
    }
    return result;
}

/** @brief Borrow completed USB data only until the ring copy finishes. */
static int Publish(TNgRtlRx *rx, const struct libusb_transfer *transfer)
{
    if (transfer->status != LIBUSB_TRANSFER_COMPLETED || transfer->actual_length <= 0 ||
        transfer->actual_length > transfer->length || (transfer->actual_length & 1)) {
        return LIBUSB_ERROR_IO;
    }
    TNgIqView view = {0};
    view.format = NG_FORMAT_CU8;
    view.samples = (const TNgIq8 *)(const void *)transfer->buffer;
    view.meta.firstSample = rx->ingress->received;
    view.meta.count = (size_t)transfer->actual_length / 2;
    if (view.meta.firstSample == 0) {
        double seconds = NgMonotonicSeconds() - rx->startedAt;
        NgMutexLock(&rx->ingress->mutex);
        rx->ingress->published.firstTransferSeconds = seconds;
        rx->ingress->published.firstTransferSamples = view.meta.count;
        NgMutexUnlock(&rx->ingress->mutex);
    }
    return NgIngressSubmit(rx->ingress, &view) == NG_OK ? LIBUSB_SUCCESS : LIBUSB_ERROR_IO;
}

/** @brief Recycle slots only after their predecessor and current payload have been published. */
static void LIBUSB_CALL Complete(struct libusb_transfer *transfer)
{
    TNgRtlRxSlot *slot = transfer->user_data;
    TNgRtlRx *rx = slot->owner;
    slot->submitted = 0;
    --rx->pending;
    if (!rx->draining && !rx->failure && !NgAtomicGet(rx->stop) &&
        transfer->status != LIBUSB_TRANSFER_COMPLETED) {
        rx->failure = transfer->status == LIBUSB_TRANSFER_NO_DEVICE ? LIBUSB_ERROR_NO_DEVICE
                                                                    : LIBUSB_ERROR_IO;
    }
    slot->ready = 1;
    while (!rx->draining && !rx->failure && !NgAtomicGet(rx->stop)) {
        TNgRtlRxSlot *next = &rx->slots[rx->next];
        if (!next->ready) {
            break;
        }
        next->ready = 0;
        rx->failure = Publish(rx, next->usb);
        if (!rx->failure) {
            rx->next = (rx->next + 1) % rx->count;
            rx->failure = Submit(next);
        }
    }
}

/** @brief Wait briefly for completions, leaving bounded time to observe stop. */
static int Events(libusb_context *usb)
{
    struct timeval timeout = {0, 20000};
    return libusb_handle_events_timeout(usb, &timeout);
}

/** @brief Cancel every outstanding request and retire all callbacks before free. */
static void Drain(TNgRtlRx *rx, libusb_context *usb)
{
    rx->draining = 1;
    for (size_t index = 0; index < rx->count; ++index) {
        if (rx->slots[index].submitted) {
            (void)libusb_cancel_transfer(rx->slots[index].usb);
        }
    }
    while (rx->pending != 0) {
        int result = Events(usb);
        if (result != LIBUSB_SUCCESS && result != LIBUSB_ERROR_INTERRUPTED) {
            NgSleepMs(1);
        }
    }
}

/** @brief Run the ordered USB pump with all storage allocated before enabling the endpoint. */
int NgRtl2832uReceive(libusb_context *usb, libusb_device_handle *handle, TNgIngress *ingress,
                      TNgAtomicInt *stop, TNgError *error)
{
    size_t bytes = ingress->config.rtlTransferBytes;
    size_t count = ingress->config.rtlTransferCount;
    bytes = bytes ? bytes : NG_RTL_TRANSFER_DEFAULT_BYTES;
    count = count ? count : NG_RTL_TRANSFER_DEFAULT_COUNT;
    if (ingress->format != NG_FORMAT_CU8 || bytes > NG_RTL_TRANSFER_DEFAULT_BYTES ||
        bytes % NG_RTL_TRANSFER_ALIGNMENT_BYTES || count > NG_RTL_TRANSFER_MAX_COUNT) {
        NgFail(error, "Invalid RTL2832U CU8 transfer geometry");
        NgIngressTransportError(ingress);
        return NG_ERROR;
    }

    TNgRtlRx rx = {0};
    rx.ingress = ingress;
    rx.stop = stop;
    rx.count = count;
    rx.slots = calloc(count, sizeof(*rx.slots));
    unsigned char *payloads = malloc(count * bytes);
    if (!rx.slots || !payloads) {
        rx.failure = LIBUSB_ERROR_NO_MEM;
    }
    for (size_t index = 0; !rx.failure && index < count; ++index) {
        TNgRtlRxSlot *slot = &rx.slots[index];
        slot->usb = libusb_alloc_transfer(0);
        if (!slot->usb) {
            rx.failure = LIBUSB_ERROR_NO_MEM;
            break;
        }
        slot->owner = &rx;
        libusb_fill_bulk_transfer(slot->usb, handle, 0x81, payloads + index * bytes, (int)bytes,
                                  Complete, slot, 0);
    }
    for (size_t index = 0; !rx.failure && !NgAtomicGet(stop) && index < count; ++index) {
        rx.failure = Submit(&rx.slots[index]);
    }
    if (!rx.failure && !NgAtomicGet(stop)) {
        TNgRtl2832u device = NgRtl2832uUsb(handle);
        rx.startedAt = NgMonotonicSeconds();
        if (NgRtl2832uResetFifo(&device) != 0) {
            rx.failure = LIBUSB_ERROR_IO;
        }
    }
    double lastProgress = rx.startedAt;
    uint64_t previousSamples = ingress->received;
    while (!rx.failure && !NgAtomicGet(stop)) {
        int result = Events(usb);
        if (result != LIBUSB_ERROR_INTERRUPTED && !rx.failure) {
            rx.failure = result;
        }
        double now = NgMonotonicSeconds();
        if (ingress->received != previousSamples) {
            previousSamples = ingress->received;
            lastProgress = now;
        } else if (!rx.failure && now - lastProgress >= 2.0) {
            rx.failure = LIBUSB_ERROR_TIMEOUT;
        }
    }
    if (rx.slots) {
        Drain(&rx, usb);
        for (size_t index = 0; index < count; ++index) {
            if (rx.slots[index].usb) {
                libusb_free_transfer(rx.slots[index].usb);
            }
        }
    }
    free(payloads);
    free(rx.slots);
    if (NgAtomicGet(&ingress->failure) == 2) {
        NgFail(error, "RTL2832U native ingress overflow");
    } else if (rx.failure) {
        NgFail(error, "RTL2832U bulk RX failed (%d)", rx.failure);
        if (NgAtomicGet(&ingress->failure) == 0) {
            NgIngressTransportError(ingress);
        }
    }
    return rx.failure ? NG_ERROR : NG_OK;
}
