"""Exercise the firmware math in C, independent of camera/model output."""
import subprocess
from pathlib import Path


def test_face_geometry_and_rotation(tmp_path):
    root = Path(__file__).resolve().parents[1]
    source = tmp_path / "face.c"
    source.write_text(r'''
#include <assert.h>
#include "tab5_face_pose.h"
int main(void) {
    // MNP template order: eye, mouth, nose, eye, mouth.
    int k[10] = {20,20, 25,60, 40,40, 60,20, 55,60};
    tab5_face_pose_t p;
    assert(tab5_face_pose(k, &p));
    assert(fabsf(p.x) < .001f && fabsf(p.y) < .001f && fabsf(p.roll) < .001f);
    k[4] = 50;
    assert(tab5_face_pose(k, &p) && p.x > .4f);
    k[4] = 30;
    assert(tab5_face_pose(k, &p) && p.x < -.4f);
    k[4] = 40; k[5] = 50;
    assert(tab5_face_pose(k, &p) && p.y > .4f);
    k[5] = 30;
    assert(tab5_face_pose(k, &p) && p.y < -.4f);
    // Translation and scale must not change the normalized pose.
    tab5_face_pose_t before = p;
    for (int i = 0; i < 10; ++i) k[i] = k[i] * 3 + 100;
    assert(tab5_face_pose(k, &p));
    assert(fabsf(p.x - before.x) < .001f && fabsf(p.y - before.y) < .001f);
    int tilted[10] = {20,20, 0,60, 30,50, 60,40, 40,80};
    assert(tab5_face_pose(tilted, &p));
    assert(fabsf(p.x) < .001f && fabsf(p.y) < .001f && p.roll > 24);
    unsigned short colors[5] = {0, 0xf800, 0x07e0, 0x001f, 0xffff};
    unsigned char bytes[15], expected_rgb[15] = {0,0,0, 248,0,0, 0,252,0, 0,0,248, 248,252,248};
    tab5_rgb888(colors,bytes,5);
    for (int i=0;i<15;i++) assert(bytes[i]==expected_rgb[i]);
    int center[4] = {120,50,199,129}, left[4] = {0,0,39,39}, invalid[4] = {0,0,320,180};
    assert(tab5_face_center(center,320,180,&p) && p.x==0 && p.y==0 && p.roll==0);
    assert(tab5_face_center(left,320,180,&p) && p.x<0 && p.y<0);
    assert(!tab5_face_center(invalid,320,180,&p));
    int bad[10] = {0};
    assert(!tab5_face_pose(bad, &p));
    int upside_down[10] = {20,60,25,20,40,40,60,60,55,20};
    assert(!tab5_face_pose(upside_down, &p));
    tab5_face_pose_t smooth = {0}, target = {1,-1,25};
    tab5_face_smooth(&smooth, target);
    assert(smooth.x > 0 && smooth.x < 1 && smooth.roll < 25);
    for (int i = 0; i < 60; ++i) tab5_face_smooth(&smooth, (tab5_face_pose_t){0});
    assert(fabsf(smooth.x) < .001f && fabsf(smooth.roll) < .001f);
    unsigned short src[8*12], dst[6];
    for (int i = 0; i < 96; ++i) src[i] = i;
    // Sample every fourth pixel before rotating the same 2x3 grid.
    unsigned short expected[4][6] = {
        {0,4,32,36,64,68}, {64,32,0,68,36,4},
        {68,64,36,32,4,0}, {4,36,68,0,32,64}
    };
    for (int turn=0; turn<4; ++turn) {
        tab5_face_rotate(src, 8, 12, dst, turn);
        for (int i=0; i<6; ++i) assert(dst[i]==expected[turn][i]);
    }
    tab5_face_search_t search = {0};
    assert(search.turn == 0);
    for (int i=0; i<4; ++i) {
        assert(search.turn == i);
        tab5_face_update(&search, false);
    }
    assert(search.turn == 0);
    tab5_face_update(&search, true);
    for (int i=0; i<3; ++i) tab5_face_update(&search, false);
    assert(search.turn == 0);
    tab5_face_update(&search, false);
    assert(search.turn == 1);
    tab5_face_update(&search, true);
    assert(search.turn == 1);
    return 0;
}
''')
    binary = tmp_path / "face"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-I", str(root / "firmware/main"),
                    str(source), "-lm", "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
