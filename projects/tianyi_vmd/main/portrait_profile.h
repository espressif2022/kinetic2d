#pragma once
#include <stdint.h>
// Coordinates in the registered, neutral 480-space artwork. Each side is
// screen-relative in the front view. The motion loader handles anatomical sides.
typedef struct {
    float axis, waist, neck_pivot, front_limit, profile_limit, neck_top, neck_base, shoulder_y;
    float shoulder, elbow_x, elbow_y, wrist_x, wrist_y;
    float sleeve_blend, sleeve_hold;
    float leg_spacing, leg_start, thigh_length, shin_length, ankle_height;
    float head_seat, collar_depth, minimum_projection;
    int eye_x[2], eye_y, mouth_x, mouth_y;
    const char *open_hand, *closed_hand;
    uint32_t ink, skin, shade;
} PortraitProfile;

static const PortraitProfile stage_default_profile = {
    .axis=239, .waist=236, .neck_pivot=183, .front_limit=21, .profile_limit=13, .neck_top=175, .neck_base=194, .shoulder_y=194,
    .shoulder=29, .elbow_x=38, .elbow_y=224, .wrist_x=56, .wrist_y=258,
    .sleeve_blend=17, .sleeve_hold=.52f,
    .leg_spacing=12.5f, .leg_start=58, .thigh_length=36, .shin_length=56, .ankle_height=150,
    .head_seat=3.f,
    .eye_x={220,260}, .eye_y=145, .mouth_x=239, .mouth_y=163,
    .open_hand="arm_r_hand", .closed_hand="arm_l_hand",
    .ink=0xffb58779, .skin=0xffffe4d4, .shade=0xfff9d3be
};
