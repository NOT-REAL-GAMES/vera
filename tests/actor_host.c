// Deliberately compile this consumer as C, without C++ types or internal headers.
#include <vera/vera.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { width = 256, height = 144, pixels = width * height };
static uint32_t a[pixels], b[pixels], c[pixels], d[pixels], e[pixels], f[pixels];
static uint32_t g[pixels], h[pixels], i[pixels], j[pixels], k[pixels], w0[pixels], w1[pixels];

#define EXPECT(expr)                                                                                           \
    do {                                                                                                       \
        if (!(expr)) {                                                                                         \
            fprintf(stderr, "actor_host.c:%d failed %s\n", __LINE__, #expr);                                   \
            goto cleanup;                                                                                      \
        }                                                                                                      \
    } while (0)

#define EXPECT_FAIL(expr)                                                                                      \
    do {                                                                                                       \
        if ((expr) || !vera_error() || !*vera_error()) {                                                       \
            fprintf(stderr, "actor_host.c:%d expected failure %s\n", __LINE__, #expr);                         \
            goto cleanup;                                                                                      \
        }                                                                                                      \
    } while (0)

static int capture(Vera *v, VeraFrame *frame, uint32_t *out) {
    VeraTicket ticket = {0};
    frame->capture = 1;
    if (!vera_render(v, frame, &ticket))
        return 0;
    return vera_read(v, ticket.value, out, NULL, pixels);
}

static int same(const uint32_t *x, const uint32_t *y) { return memcmp(x, y, sizeof(a)) == 0; }

static int different(const uint32_t *x, const uint32_t *y) {
    int count = 0;
    for (int p = 0; p < pixels; ++p) {
        int dr = (int)(x[p] & 255u) - (int)(y[p] & 255u);
        int dg = (int)((x[p] >> 8) & 255u) - (int)((y[p] >> 8) & 255u);
        int db = (int)((x[p] >> 16) & 255u) - (int)((y[p] >> 16) & 255u);
        if (dr < 0) dr = -dr;
        if (dg < 0) dg = -dg;
        if (db < 0) db = -db;
        if (dr > 8 || dg > 8 || db > 8)
            ++count;
    }
    return count > 32;
}

int main(int argc, char **argv) {
    Vera *v = NULL;
    VeraConfig config = vera_default_config();
    VeraFrame frame = vera_default_frame();
    VeraActorInfo skinned = {0}, morph = {0};
    union {
        uint32_t bits;
        float value;
    } nan = {0x7fc00000u};
    int status = 1;
    if (argc != 2) {
        fprintf(stderr, "usage: actor_host_test actor.vera\n");
        return 2;
    }
    config.scene = argv[1];
    config.width = width;
    config.height = height;
    config.temporal = 0;
    config.scale_percent = 100;
    config.flags = VERA_PREPASS | VERA_DAYLIGHT;
    v = vera_create(&config);
    if (!v) {
        fprintf(stderr, "Actor renderer initialization failed: %s\n", vera_error());
        goto cleanup;
    }
    frame.work = VERA_WORLD;
    frame.manual_camera = 1;
    frame.camera_cut = 1;
    frame.effects = 0;
    frame.budget_ms = 0;
    frame.eye[0] = 2.2f;
    frame.eye[1] = 0.6f;
    frame.eye[2] = 4.5f;
    frame.target[0] = 2.3f;
    frame.target[1] = 0.4f;
    frame.target[2] = 0.0f;

    EXPECT(vera_actor_count(v) == 2);
    EXPECT(vera_actor_count(NULL) == 0);
    EXPECT(vera_actor_info(v, 0, &skinned) == 1);
    EXPECT(strcmp(skinned.name, "skinned") == 0 && skinned.joint_count == 2 &&
           skinned.target_count == 0 && skinned.clip_count == 3);
    EXPECT(vera_actor_info(v, 1, &morph) == 1);
    EXPECT(strcmp(morph.name, "morph") == 0 && morph.joint_count == 1 &&
           morph.target_count == 2 && morph.clip_count == 3);
    EXPECT_FAIL(vera_actor_info(v, 2, &skinned));
    EXPECT_FAIL(vera_actor_info(v, 0, NULL));
    EXPECT_FAIL(vera_actor_play(v, 2, 0, 0, 0));
    EXPECT_FAIL(vera_actor_play(v, 0, 3, 0, 0));
    EXPECT_FAIL(vera_actor_play(v, 0, 0, 0, 2));
    EXPECT_FAIL(vera_actor_play(v, 0, 0, nan.value, 0));

    // Built-in playback: default clip, start offset, looping and clamping.
    // Both actors are addressed together so whole-frame comparisons remain valid.
    frame.seconds = 0.25f;
    EXPECT(capture(v, &frame, a));
    EXPECT(vera_actor_play(v, 0, 0, 0.25f, 0));
    EXPECT(vera_actor_play(v, 1, 0, 0.25f, 0));
    frame.seconds = 0.0f;
    EXPECT(capture(v, &frame, b));
    EXPECT(same(a, b));
    EXPECT(vera_actor_play(v, 0, 0, 0.0f, 1));
    EXPECT(vera_actor_play(v, 1, 0, 0.0f, 1));
    frame.seconds = 0.0f;
    EXPECT(capture(v, &frame, c));
    frame.seconds = 1.0f;
    EXPECT(capture(v, &frame, d));
    EXPECT(same(c, d));
    EXPECT(different(c, a));
    EXPECT(vera_actor_play(v, 0, 0, 0.0f, 0));
    EXPECT(vera_actor_play(v, 1, 0, 0.0f, 0));
    frame.seconds = 1.0f;
    EXPECT(capture(v, &frame, e));
    frame.seconds = 2.0f;
    EXPECT(capture(v, &frame, f));
    EXPECT(same(e, f));
    EXPECT(different(e, c));
    frame.seconds = 0.5f;
    EXPECT(capture(v, &frame, g));
    EXPECT(vera_actor_play(v, 0, 1, 0.0f, 0));
    EXPECT(capture(v, &frame, h));
    EXPECT(different(h, g));
    EXPECT(vera_actor_play(v, 0, 0, 0.25f, 0));
    EXPECT(vera_actor_play(v, 1, 0, 0.25f, 0));
    frame.seconds = 0.0f;
    EXPECT(capture(v, &frame, h));
    EXPECT(same(h, a));

    // Host morph weights override the built-in weights until playback is selected.
    const float zero_weights[2] = {0.f, 0.f};
    const float one_weights[2] = {1.f, 1.f};
    const float bad_weights[2] = {nan.value, 0.f};
    EXPECT_FAIL(vera_actor_set_weights(v, 2, zero_weights, 2));
    EXPECT_FAIL(vera_actor_set_weights(v, 1, zero_weights, 1));
    EXPECT_FAIL(vera_actor_set_weights(v, 1, NULL, 2));
    EXPECT_FAIL(vera_actor_set_weights(v, 1, bad_weights, 2));
    frame.seconds = 0.0f;
    EXPECT(vera_actor_set_weights(v, 1, zero_weights, 2));
    EXPECT(capture(v, &frame, w0));
    EXPECT(vera_actor_set_weights(v, 1, one_weights, 2));
    EXPECT(capture(v, &frame, w1));
    EXPECT(different(w0, w1));
    EXPECT(vera_actor_play(v, 1, 0, 0.25f, 0));
    EXPECT(capture(v, &frame, i));
    EXPECT(same(i, a));

    // Host global joint transforms: Vera applies the inverse bind matrices.
    float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float shifted[32] = {
        1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1, 0, 0, 0, 0, 1,
        1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 0, 0, 0, 0, 1,
    };
    float bad_joint[32];
    memcpy(bad_joint, shifted, sizeof(shifted));
    bad_joint[5] = nan.value;
    EXPECT_FAIL(vera_actor_set_joints(v, 2, shifted, 2));
    EXPECT_FAIL(vera_actor_set_joints(v, 0, shifted, 1));
    EXPECT_FAIL(vera_actor_set_joints(v, 0, NULL, 2));
    EXPECT_FAIL(vera_actor_set_joints(v, 0, bad_joint, 2));
    EXPECT(vera_actor_set_joints(v, 0, shifted, 2));
    frame.seconds = 0.0f;
    EXPECT(capture(v, &frame, j));
    EXPECT(different(j, a));
    EXPECT(vera_actor_set_joints(v, 0, identity, 2));
    EXPECT(capture(v, &frame, k));
    EXPECT(different(j, k));
    EXPECT(vera_actor_play(v, 0, 0, 0.25f, 0));
    EXPECT(capture(v, &frame, i));
    EXPECT(same(i, a));
    EXPECT(vera_validation_errors(v) == 0);
    puts("Actor host API count, info, playback, weights, joints and errors passed");
    status = 0;
cleanup:
    vera_destroy(v);
    return status;
}
