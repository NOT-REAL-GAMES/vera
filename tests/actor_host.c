// Deliberately compile this consumer as C, without C++ types or internal headers.
#include <vera/vera.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { width = 256, height = 144, pixels = width * height };
static uint32_t a[pixels], b[pixels], c[pixels], d[pixels], e[pixels], f[pixels];
static uint32_t g[pixels], h[pixels], i[pixels], j[pixels], k[pixels], w0[pixels], w1[pixels];
static uint32_t s0[pixels], s1[pixels], s2[pixels], r0[pixels], r1[pixels], r2[pixels];
static uint32_t base0[pixels], base1[pixels], reset[pixels], hidden[pixels], far[pixels];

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

static void aim(VeraFrame *frame) {
    frame->work = VERA_WORLD;
    frame->manual_camera = 1;
    frame->camera_cut = 1;
    frame->budget_ms = 0;
    frame->eye[0] = 2.2f;
    frame->eye[1] = 0.6f;
    frame->eye[2] = 4.5f;
    frame->target[0] = 2.3f;
    frame->target[1] = 0.4f;
    frame->target[2] = 0.0f;
}

enum { run_base, run_reset, run_hidden, run_far };
static const float far_away[16] = {1, 0, 0, 1000, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

#define sparse_flags (VERA_ENABLE_RT | VERA_SPARSE_RT | VERA_DEFERRED | VERA_COMPACT | VERA_RESIDENT | VERA_DAYLIGHT)
#define denoise_flags (VERA_ENABLE_RT | VERA_DENOISE_RT | VERA_DEFERRED | VERA_COMPACT | VERA_RESIDENT | VERA_DAYLIGHT)

// RT with temporal reconstruction. Every run starts from a new renderer and
// renders the same frame sequence, so the final frames are comparable. The
// skinned strip loops its clip to give it real motion.
static int temporal_run(const char *scene, uint32_t flags, int mode, uint32_t *out) {
    VeraConfig config = vera_default_config();
    VeraFrame frame = vera_default_frame();
    VeraTicket ticket = {0};
    int ok = 0;
    config.scene = scene;
    config.width = width;
    config.height = height;
    config.temporal = 2;
    config.jitter = 1;
    config.scale_percent = 100;
    config.flags = flags;
    Vera *v = vera_create(&config);
    if (!v) {
        fprintf(stderr, "Temporal actor renderer 0x%x initialization failed: %s\n", flags, vera_error());
        return 0;
    }
    aim(&frame);
    frame.effects = 15;
    if (!vera_actor_play(v, 0, 0, 0.f, 1))
        goto done;
    if (mode == run_hidden && !vera_actor_set_visible(v, 1, 0))
        goto done;
    if (mode == run_far && !vera_actor_set_transform(v, 1, far_away))
        goto done;
    for (int n = 0; n < 12; ++n) {
        frame.seconds = 0.05f * (float)n;
        frame.camera_cut = n == 0;
        if (n == 11) {
            if (mode == run_reset && !vera_actor_reset_history(v, 0))
                goto done;
            if (!capture(v, &frame, out))
                goto done;
        } else {
            frame.capture = 0;
            if (!vera_render(v, &frame, &ticket))
                goto done;
        }
    }
    if (vera_validation_errors(v) != 0) {
        fprintf(stderr, "Temporal actor run 0x%x reported validation errors\n", flags);
        goto done;
    }
    ok = 1;
done:
    if (!ok)
        fprintf(stderr, "Temporal actor run 0x%x mode %d failed: %s\n", flags, mode, vera_error() ? vera_error() : "");
    vera_destroy(v);
    return ok;
}

int main(int argc, char **argv) {
    Vera *v = NULL;
    VeraConfig config = vera_default_config();
    VeraFrame frame = vera_default_frame();
    VeraActorInfo skinned = {0}, morph = {0}, still = {0};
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
    aim(&frame);
    frame.effects = 0;

    EXPECT(vera_actor_count(v) == 3);
    EXPECT(vera_actor_count(NULL) == 0);
    EXPECT(vera_actor_info(v, 0, &skinned) == 1);
    EXPECT(strcmp(skinned.name, "skinned") == 0 && skinned.joint_count == 2 &&
           skinned.target_count == 0 && skinned.clip_count == 4);
    EXPECT(vera_actor_info(v, 1, &morph) == 1);
    EXPECT(strcmp(morph.name, "morph") == 0 && morph.joint_count == 1 &&
           morph.target_count == 2 && morph.clip_count == 3);
    EXPECT(vera_actor_info(v, 2, &still) == 1);
    EXPECT(strcmp(still.name, "still") == 0 && still.joint_count == 1 &&
           still.target_count == 2 && still.clip_count == 0);
    EXPECT_FAIL(vera_actor_info(v, 3, &skinned));
    EXPECT_FAIL(vera_actor_info(v, 0, NULL));
    EXPECT_FAIL(vera_actor_play(v, 3, 0, 0, 0));
    EXPECT_FAIL(vera_actor_play(v, 0, 4, 0, 0));
    EXPECT_FAIL(vera_actor_play(v, 2, 0, 0, 0));
    EXPECT_FAIL(vera_actor_play(v, 3, VERA_ACTOR_CLIP_NONE, 0, 0));
    EXPECT_FAIL(vera_actor_play(v, 0, 0, 0, 2));
    EXPECT_FAIL(vera_actor_play(v, 0, 0, nan.value, 0));

    // Built-in playback: default clip, start offset, looping and clamping.
    // All actors are addressed together so whole-frame comparisons remain valid.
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

    // A looping clip whose keys start at 2 wraps within [2, 3]: at 0.25,
    // 1.25 and -0.75 seconds it matches the [0, 1] clip at 0.25 seconds.
    // The morphing actor's start offset keeps it at 0.25 s in every frame.
    EXPECT(vera_actor_play(v, 0, 3, 0.0f, 1));
    EXPECT(vera_actor_play(v, 1, 0, 0.0f, 0));
    frame.seconds = 0.25f;
    EXPECT(capture(v, &frame, r0));
    EXPECT(same(r0, a));
    EXPECT(vera_actor_play(v, 1, 0, -1.0f, 0));
    frame.seconds = 1.25f;
    EXPECT(capture(v, &frame, r1));
    EXPECT(same(r1, a));
    EXPECT(vera_actor_play(v, 1, 0, 1.0f, 0));
    frame.seconds = -0.75f;
    EXPECT(capture(v, &frame, r2));
    EXPECT(same(r2, a));
    // Without looping the late clip clamps to its first key before 2 s.
    EXPECT(vera_actor_play(v, 0, 3, 0.0f, 0));
    EXPECT(vera_actor_play(v, 1, 0, 0.0f, 0));
    frame.seconds = 0.25f;
    EXPECT(capture(v, &frame, r1));
    EXPECT(different(r1, a));
    EXPECT(vera_actor_play(v, 0, 0, 0.25f, 0));
    EXPECT(vera_actor_play(v, 1, 0, 0.25f, 0));

    // Host morph weights override the built-in weights until playback is selected.
    const float zero_weights[2] = {0.f, 0.f};
    const float one_weights[2] = {1.f, 1.f};
    const float bad_weights[2] = {nan.value, 0.f};
    EXPECT_FAIL(vera_actor_set_weights(v, 3, zero_weights, 2));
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
    // Joint 0 at the origin, joint 1 at its rest offset turned 90 degrees
    // about Z, so the strip folds out of its rest line.
    float folded[32] = {
        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,
        0, -1, 0, 1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,
    };
    float bad_joint[32];
    memcpy(bad_joint, shifted, sizeof(shifted));
    bad_joint[5] = nan.value;
    EXPECT_FAIL(vera_actor_set_joints(v, 3, shifted, 2));
    EXPECT_FAIL(vera_actor_set_joints(v, 0, shifted, 1));
    EXPECT_FAIL(vera_actor_set_joints(v, 0, NULL, 2));
    EXPECT_FAIL(vera_actor_set_joints(v, 0, bad_joint, 2));
    EXPECT(vera_actor_set_joints(v, 0, shifted, 2));
    frame.seconds = 0.0f;
    EXPECT(capture(v, &frame, j));
    EXPECT(different(j, a));
    EXPECT(vera_actor_set_joints(v, 0, folded, 2));
    EXPECT(capture(v, &frame, k));
    EXPECT(different(j, k));
    EXPECT(vera_actor_play(v, 0, 0, 0.25f, 0));
    EXPECT(capture(v, &frame, i));
    EXPECT(same(i, a));

    // A clip-less actor clears its weight and joint overrides with
    // VERA_ACTOR_CLIP_NONE and returns to the rest pose.
    EXPECT(capture(v, &frame, s0));
    EXPECT(vera_actor_set_weights(v, 2, one_weights, 2));
    EXPECT(capture(v, &frame, s1));
    EXPECT(different(s0, s1));
    EXPECT(vera_actor_play(v, 2, VERA_ACTOR_CLIP_NONE, 0.0f, 0));
    EXPECT(capture(v, &frame, s2));
    EXPECT(same(s0, s2));
    EXPECT(vera_actor_set_joints(v, 2, shifted, 1));
    EXPECT(capture(v, &frame, s1));
    EXPECT(different(s0, s1));
    EXPECT(vera_actor_play(v, 2, VERA_ACTOR_CLIP_NONE, 0.0f, 0));
    EXPECT(capture(v, &frame, s2));
    EXPECT(same(s0, s2));
    // The sentinel also selects the rest pose on an actor with clips.
    EXPECT(vera_actor_play(v, 0, VERA_ACTOR_CLIP_NONE, 0.0f, 0));
    EXPECT(capture(v, &frame, s1));
    EXPECT(different(s1, a));
    EXPECT(vera_actor_play(v, 0, 0, 0.25f, 0));
    EXPECT(capture(v, &frame, s2));
    EXPECT(same(s2, a));

    // Root transform, row-major affine, applied after the pose.
    const float lift[16] = {1, 0, 0, 0, 0, 1, 0, 0.5f, 0, 0, 1, 0, 0, 0, 0, 1};
    float bad_transform[16];
    memcpy(bad_transform, lift, sizeof(lift));
    bad_transform[7] = nan.value;
    float projective[16];
    memcpy(projective, lift, sizeof(lift));
    projective[14] = 0.25f;
    EXPECT_FAIL(vera_actor_set_transform(v, 3, lift));
    EXPECT_FAIL(vera_actor_set_transform(v, 1, NULL));
    EXPECT_FAIL(vera_actor_set_transform(v, 1, bad_transform));
    EXPECT_FAIL(vera_actor_set_transform(v, 1, projective));
    EXPECT(vera_actor_set_transform(v, 1, lift));
    EXPECT(capture(v, &frame, s1));
    EXPECT(different(s1, a));
    // Playback and overrides keep the root transform.
    EXPECT(vera_actor_play(v, 1, 0, 0.25f, 0));
    EXPECT(capture(v, &frame, s2));
    EXPECT(same(s1, s2));
    EXPECT(vera_actor_set_transform(v, 1, identity));
    EXPECT(capture(v, &frame, s2));
    EXPECT(same(s2, a));

    // Visibility: a hidden actor draws nothing, exactly like one moved far
    // out of view, and showing it restores the frame.
    EXPECT_FAIL(vera_actor_set_visible(v, 3, 0));
    EXPECT_FAIL(vera_actor_set_visible(v, 1, 2));
    EXPECT(vera_actor_set_visible(v, 1, 0));
    EXPECT(capture(v, &frame, s1));
    EXPECT(different(s1, a));
    EXPECT(vera_actor_set_visible(v, 1, 1));
    EXPECT(vera_actor_set_transform(v, 1, far_away));
    EXPECT(capture(v, &frame, s2));
    EXPECT(same(s1, s2));
    EXPECT(vera_actor_set_transform(v, 1, identity));
    EXPECT(capture(v, &frame, s2));
    EXPECT(same(s2, a));

    // History reset is accepted on any actor and harmless without temporal history.
    EXPECT_FAIL(vera_actor_reset_history(v, 3));
    EXPECT(vera_actor_reset_history(v, 0));
    EXPECT(capture(v, &frame, s2));
    EXPECT(same(s2, a));
    EXPECT(vera_validation_errors(v) == 0);
    vera_destroy(v);
    v = NULL;

    // Sparse RT with temporal history: runs are reproducible, a history
    // reset changes the reconstructed frame, and a hidden actor leaves the
    // same frame as one moved out of every ray's reach.
    // Full-rate RT with ray denoising follows the same rules.
    for (int pass = 0; pass < 2; ++pass) {
        const uint32_t flags = pass ? denoise_flags : sparse_flags;
        EXPECT(temporal_run(argv[1], flags, run_base, base0));
        EXPECT(temporal_run(argv[1], flags, run_base, base1));
        EXPECT(same(base0, base1));
        EXPECT(temporal_run(argv[1], flags, run_reset, reset));
        EXPECT(!same(reset, base0));
        EXPECT(temporal_run(argv[1], flags, run_hidden, hidden));
        EXPECT(different(hidden, base0));
        EXPECT(temporal_run(argv[1], flags, run_far, far));
        EXPECT(same(hidden, far));
    }
    puts("Actor host API count, info, playback, looping, weights, joints, rest pose, transform, "
         "visibility, history reset, sparse RT and ray denoising passed");
    status = 0;
cleanup:
    vera_destroy(v);
    return status;
}
