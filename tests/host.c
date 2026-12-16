// Deliberately compile this consumer as C, without C++ types or internal headers.
#include <vera/vera.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Callback {
    VkQueue queue;
    unsigned calls;
};

static VkResult on_submit(void *user, VkQueue queue, const VkSubmitInfo2 *batch) {
    struct Callback *state = user;
    if (queue != state->queue || !batch || !batch->commandBufferInfoCount || !batch->signalSemaphoreInfoCount)
        return VK_ERROR_INITIALIZATION_FAILED;
    ++state->calls;
    return vkQueueSubmit2(queue, 1, batch, VK_NULL_HANDLE);
}

#define EXPECT(expr)                                                                                           \
    do {                                                                                                       \
        if (!(expr)) {                                                                                         \
            fprintf(stderr, "host.c:%d failed %s\n", __LINE__, #expr);                                         \
            goto cleanup;                                                                                      \
        }                                                                                                      \
    } while (0)

static int wait_for(VkDevice device, VeraTicket ticket) {
    VkSemaphoreWaitInfo wait = {0};
    wait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    wait.semaphoreCount = 1;
    wait.pSemaphores = &ticket.complete;
    wait.pValues = &ticket.value;
    return vkWaitSemaphores(device, &wait, UINT64_C(10000000000)) == VK_SUCCESS;
}

int main(int argc, char **argv) {
    enum { width = 256, height = 144, pixels = width * height };
    static uint32_t reference[pixels], result[pixels];
    Vera *owner = NULL, *guest = NULL;
    VeraConfig config = vera_default_config();
    VeraFrame frame = vera_default_frame();
    VeraTicket first, ticket, last;
    VeraBackend backend;
    struct Callback callback = {0};
    int status = 1;
    config.width = width;
    config.height = height;
    if (argc > 1)
        config.gpu = (uint32_t)strtoul(argv[1], NULL, 10);
    if (getenv("VERA_TEST_VALIDATE"))
        config.flags = VERA_VALIDATE;

    EXPECT(config.abi_version == VERA_ABI_VERSION);
    ++config.abi_version;
    EXPECT(!vera_create(&config) && *vera_error());
    config.abi_version = VERA_ABI_VERSION;
    owner = vera_create(&config);
    if (!owner)
        fprintf(stderr, "Vera initialization failed: %s\n", vera_error());
    EXPECT(owner);
    frame.seconds = .25f;
    frame.work = VERA_PATCHES;
    frame.capture = 1;
    EXPECT(vera_render(owner, &frame, &first));
    EXPECT(vera_read(owner, first.value, reference, NULL, pixels));
    EXPECT(reference[0] != reference[pixels - 1]);

    backend = vera_backend(owner);
    EXPECT(backend.device && backend.queue && (backend.enabled & VERA_CAP_REQUIRED));
    config.flags = 0;
    config.host = &backend;
    backend.enabled &= ~(uint32_t)VERA_CAP_REQUIRED;
    EXPECT(!vera_create(&config) && *vera_error());
    backend.enabled |= VERA_CAP_REQUIRED;
    config.flags = VERA_ENABLE_RT;
    EXPECT(!(backend.enabled & VERA_CAP_RT) && !vera_create(&config));
    config.flags = 0;
    for (int shared = 0; shared < 2; ++shared) {
        callback.queue = backend.queue;
        callback.calls = 0;
        backend.submit = shared ? on_submit : NULL;
        backend.user = shared ? &callback : NULL;
        guest = vera_create(&config);
        EXPECT(guest && vera_backend(guest).device == backend.device);
        EXPECT(!vera_wait(guest, 0, NULL));
        EXPECT(!vera_wait(guest, 1, NULL));
        VeraFrame bad = frame;
        bad.effects = VERA_REFLECTION;
        EXPECT(!vera_render(guest, &bad, &ticket));

        // Supply a real, idle host-owned image on the same queue family.
        frame.destination = first.image;
        frame.initial_layout = first.layout;
        frame.final_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        EXPECT(vera_render(guest, &frame, &ticket));
        EXPECT(ticket.complete && ticket.complete != first.complete);
        EXPECT(wait_for(backend.device, ticket));
        EXPECT(!vera_read(guest, ticket.value, result, NULL, pixels - 1));
        EXPECT(vera_read(guest, ticket.value, result, NULL, pixels));
        EXPECT(memcmp(reference, result, sizeof(reference)) == 0);

        frame.destination = VK_NULL_HANDLE;
        frame.capture = 0;
        for (unsigned i = 0; i < VERA_IN_FLIGHT; ++i)
            EXPECT(vera_render(guest, &frame, &last));
        EXPECT(!vera_wait(guest, ticket.value, NULL));
        EXPECT(!vera_wait(guest, last.value + 1, NULL));
        EXPECT(!vera_read(guest, last.value, result, NULL, pixels));
        EXPECT(callback.calls == (shared ? 1 + VERA_IN_FLIGHT : 0));

        vera_destroy(guest);
        guest = NULL;
        EXPECT(vkQueueWaitIdle(backend.queue) == VK_SUCCESS);
        frame.capture = 1;
        EXPECT(vera_render(owner, &frame, &first));
        EXPECT(wait_for(backend.device, first));
        EXPECT(vera_read(owner, first.value, result, NULL, pixels));
        EXPECT(memcmp(reference, result, sizeof(reference)) == 0);
    }
    EXPECT(vera_validation_errors(owner) == 0);
    puts("Host ownership, callback, handoff, pixels and ticket lifetime passed");
    status = 0;
cleanup:
    vera_destroy(guest);
    vera_destroy(owner);
    return status;
}
