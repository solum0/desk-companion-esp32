"""验证真实图像缓冲池的复制、边界和发送中帧的所有权。"""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CC = Path('C:/msys64/ucrt64/bin/gcc.exe')
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include "main/App/desk_companion_camera_frame_pool.c"
int main(void) {
    uint8_t memory[3*16], jpeg[17]={0xff,0xd8,1,2,3,4,0xff,0xd9};
    desk_camera_frame_pool_t pool;
    desk_camera_frame_pool_init(&pool,memory,16);
    ov3660_frame_t source={.data=jpeg,.length=8,.width=320,.height=240,.private_handle=(void*)1};
    ov3660_frame_t sending={0},queued={0},writing={0},extra={0};
    assert(desk_camera_frame_pool_copy(&pool,&source,&sending));
    assert(sending.private_handle==NULL && sending.width==320 && sending.height==240);
    assert(memcmp(sending.data,jpeg,8)==0 && sending.data!=jpeg);
    jpeg[2]=99; assert(sending.data[2]==1); // 原相机帧归还后被覆盖，不影响上传。
    assert(desk_camera_frame_pool_copy(&pool,&source,&queued));
    assert(desk_camera_frame_pool_copy(&pool,&source,&writing));
    assert(!desk_camera_frame_pool_copy(&pool,&source,&extra));
    assert(desk_camera_frame_pool_release(&pool,&queued));
    assert(queued.data==NULL && !desk_camera_frame_pool_release(&pool,&queued));
    assert(desk_camera_frame_pool_copy(&pool,&source,&queued));
    assert(sending.data[2]==1); // 替换队列旧帧不能覆盖正在发送的槽。
    assert(!desk_camera_frame_pool_release(&pool,&source));
    assert(desk_camera_frame_pool_release(&pool,&sending));
    assert(desk_camera_frame_pool_release(&pool,&queued));
    assert(desk_camera_frame_pool_release(&pool,&writing));
    source.length=17;assert(!desk_camera_frame_pool_copy(&pool,&source,&extra));
    source.length=16;assert(desk_camera_frame_pool_copy(&pool,&source,&extra));
    assert(desk_camera_frame_pool_release(&pool,&extra));
    source.length=0;assert(!desk_camera_frame_pool_copy(&pool,&source,&extra));
    for(unsigned i=0;i<3;i++) assert(!atomic_load(&pool.slots[i].borrowed));
    puts("PASS: independent JPEG copy, in-flight frame protection, capacity, exhaustion and release");
}
'''
env = os.environ.copy()
env['PATH'] = str(CC.parent) + os.pathsep + env['PATH']
with tempfile.TemporaryDirectory(prefix='camera-frame-pool-') as directory:
    path = Path(directory)
    (path / 'test.c').write_text(TEST, encoding='utf-8')
    subprocess.run([str(CC), '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1',
                    '-I'+str(ROOT), '-I'+str(ROOT / 'main/Impl'), str(path / 'test.c'),
                    '-o', str(path / 'test.exe')], check=True, env=env)
    subprocess.run([str(path / 'test.exe')], check=True, env=env)
