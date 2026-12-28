/* Included only by the generated, instrumented copy of demo.c. */
typedef struct {
    float head_pivot[2], jaw[2];
    Vec skull;
    float head_yaw, head_pitch, roll, head_scale, head_mix;
    int head_a, head_b;
    float waist[2], collar[2], collar_lx;
    Vec shirt, hip;
    float torso_yaw, chest_yaw, pelvis_yaw, tilt, torso_scale, torso_mix, front_w;
    int torso_a, torso_b;
} CaptureBinding;

static CaptureBinding binding;

static Quat turn_delta(float yaw) {
    /* The player's positive yaw points screen-right. */
    return (Quat){{0.f, -sinf(.5f * yaw), 0.f}, cosf(.5f * yaw)};
}

static void capture_turn_pose(Pose *world) {
    solve_idle_clip(world, 0, 0.f);
    Quat body = turn_delta(capture_body_yaw - yaw_of(world[PELVIS].rot));
    Vec root = world[ROOT].pos;
    for (unsigned i = 0; i < BONES; ++i) {
        Vec offset = add(world[i].pos, mul(root, -1.f));
        world[i].pos = add(root, rotate(body, offset));
        world[i].rot = compose(body, world[i].rot);
    }
    Quat head = turn_delta(capture_head_yaw - yaw_of(world[HEAD].rot));
    world[HEAD].rot = compose(head, world[HEAD].rot);
}
