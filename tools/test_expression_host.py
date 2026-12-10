"""使用实际模型、组件心情表和资源包验证表情阶段、触摸恢复与边界。"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "private/desk_companion_expression_model.h"
#include "noto_emoji.h"

int main(int argc, char **argv) {
    assert(argc == 2);
    desk_expression_model_t model = {0};
    assert(!desk_expression_should_show(NULL, DESK_DEVICE_IDLE, true, true, 0, 15000));
    assert(!desk_expression_should_show(&model, DESK_DEVICE_IDLE, false, true, 0, 15000));
    assert(!desk_expression_should_show(&model, DESK_DEVICE_IDLE, true, true, 1000, 20000));
    assert(!desk_expression_should_show(&model, DESK_DEVICE_IDLE, true, true, 15999, 20000));
    assert(desk_expression_should_show(&model, DESK_DEVICE_IDLE, true, true, 16000, 20000));
    assert(desk_expression_should_show(&model, DESK_DEVICE_WAKING, true, true, 16001, 0));
    assert(desk_expression_should_show(&model, DESK_DEVICE_LISTENING, true, true, 17000, 1000));
    assert(desk_expression_should_show(&model, DESK_DEVICE_THINKING, true, true, 18000, 2000));
    assert(desk_expression_should_show(&model, DESK_DEVICE_SPEAKING, true, true, 19000, 3000));
    assert(desk_expression_should_show(&model, DESK_DEVICE_RESUMING, true, true, 20000, 4000));
    assert(desk_expression_should_show(&model, DESK_DEVICE_IDLE, true, true, 21000, 5000));
    assert(strcmp(desk_expression_for_state(DESK_DEVICE_LISTENING,"sad"),"confident")==0);
    assert(strcmp(desk_expression_for_state(DESK_DEVICE_THINKING,"happy"),"thinking")==0);
    assert(strcmp(desk_expression_for_state(DESK_DEVICE_SPEAKING,"sad"),"sad")==0);
    assert(strcmp(desk_expression_for_state(DESK_DEVICE_SPEAKING,"invalid"),"neutral")==0);
    desk_expression_model_dismiss(&model);
    assert(!desk_expression_should_show(&model,DESK_DEVICE_WAKING,true,true,22000,6000));
    assert(!desk_expression_should_show(&model,DESK_DEVICE_SPEAKING,true,true,23000,7000));
    assert(!desk_expression_should_show(&model,DESK_DEVICE_IDLE,true,true,24000,8000));
    /* 空闲已满 15 秒，但期间的触摸/长按必须阻止切页。 */
    assert(!desk_expression_should_show(&model,DESK_DEVICE_IDLE,true,true,39000,0));
    assert(!desk_expression_should_show(&model,DESK_DEVICE_IDLE,true,true,53999,14999));
    assert(desk_expression_should_show(&model,DESK_DEVICE_IDLE,true,true,54000,15000));
    for (unsigned state=0;state<DESK_DEVICE_STATE_COUNT;state++) {
        bool dialogue=state==DESK_DEVICE_IDLE || state==DESK_DEVICE_WAKING ||
            state==DESK_DEVICE_LISTENING || state==DESK_DEVICE_THINKING ||
            state==DESK_DEVICE_SPEAKING || state==DESK_DEVICE_RESUMING;
        if(dialogue) continue;
        model.visible=true;
        assert(!desk_expression_should_show(&model,state,true,true,55000,30000));
        assert(!desk_expression_should_show(&model,DESK_DEVICE_IDLE,true,true,56000,31000));
        assert(!desk_expression_should_show(&model,DESK_DEVICE_IDLE,true,true,70999,45999));
        assert(desk_expression_should_show(&model,DESK_DEVICE_IDLE,true,true,71000,46000));
    }
    /* 独立相机屏幕即使状态通知滞后也不能抢占；返回后重新等待。 */
    assert(!desk_expression_should_show(&model,DESK_DEVICE_IDLE,true,false,72000,47000));
    assert(!desk_expression_should_show(&model,DESK_DEVICE_IDLE,true,true,73000,48000));
    assert(!desk_expression_should_show(&model,DESK_DEVICE_LISTENING,true,true,80000,55000));
    assert(!desk_expression_should_show(&model,DESK_DEVICE_IDLE,true,true,81000,56000));
    assert(desk_expression_should_show(&model,DESK_DEVICE_IDLE,true,true,96000,71000));
    assert(!desk_expression_should_show(&model,DESK_DEVICE_IDLE,false,true,97000,72000));
    /* 连续空闲计时跨越 32 位毫秒时钟回绕。 */
    assert(!desk_expression_should_show(&model,DESK_DEVICE_IDLE,true,true,UINT32_MAX-5000,20000));
    assert(!desk_expression_should_show(&model,DESK_DEVICE_IDLE,true,true,9998,34999));
    assert(desk_expression_should_show(&model,DESK_DEVICE_IDLE,true,true,9999,35000));
    assert(!desk_expression_emotion_valid(NULL));
    assert(!desk_expression_emotion_valid("../../etc"));
    assert(!desk_expression_emotion_valid("abcdefghijklmnopqrstuvwx"));
    FILE *file=fopen(argv[1],"rb");assert(file);
    fseek(file,0,SEEK_END);long size=ftell(file);rewind(file);
    unsigned char *data=malloc(size);assert(data);
    assert(fread(data,1,size,file)==(size_t)size);fclose(file);
    assert(noto_emoji_symbol_count==21);
    for(size_t i=0;i<noto_emoji_symbol_count;i++) {
        assert(desk_expression_emotion_valid(noto_emoji_symbols[i].name));
        const unsigned char *bitmap=desk_expression_find_asset(data,size,noto_emoji_symbols[i].name);
        assert(bitmap && bitmap>=data+16+21*32 && bitmap+128*128*3<=data+size);
    }
    assert(!desk_expression_find_asset(data,size,"unknown"));
    assert(!desk_expression_find_asset(NULL,size,"neutral"));
    assert(!desk_expression_find_asset(data,15,"neutral"));
    assert(!desk_expression_find_asset(data,size-1,"neutral"));
    unsigned char saved=data[0];data[0]='?';assert(!desk_expression_find_asset(data,size,"neutral"));data[0]=saved;
    uint32_t offset;memcpy(&offset,data+16+24,4);
    uint32_t invalid=(uint32_t)size;memcpy(data+16+24,&invalid,4);
    assert(!desk_expression_find_asset(data,size,noto_emoji_symbols[0].name));
    memcpy(data+16+24,&offset,4);
    memset(data+16,'x',24);assert(!desk_expression_find_asset(data,size,"neutral"));
    desk_expression_config_t config=DESK_EXPRESSION_CONFIG_DEFAULT;
    strcpy(config.default_emotion,"happy");strcpy(config.listening,"cool");
    strcpy(config.thinking,"confused");strcpy(config.speaking,"loving");
    assert(desk_expression_config_valid(&config));desk_expression_config_set(&config);
    assert(strcmp(desk_expression_for_state(DESK_DEVICE_IDLE,"sad"),"happy")==0);
    assert(strcmp(desk_expression_for_state(DESK_DEVICE_LISTENING,"sad"),"cool")==0);
    assert(strcmp(desk_expression_for_state(DESK_DEVICE_THINKING,"sad"),"confused")==0);
    assert(strcmp(desk_expression_for_state(DESK_DEVICE_SPEAKING,"sad"),"loving")==0);
    strcpy(config.speaking,"backend");desk_expression_config_set(&config);
    assert(strcmp(desk_expression_for_state(DESK_DEVICE_SPEAKING,"bad"),"happy")==0);
    config.enabled=false;desk_expression_config_set(&config);
    assert(!desk_expression_should_show(&model,DESK_DEVICE_IDLE,true,true,10000,35001));
    config.enabled=true;config.auto_ready=false;desk_expression_config_set(&config);
    model=(desk_expression_model_t){0};
    assert(!desk_expression_should_show(&model,DESK_DEVICE_IDLE,true,true,11000,36000));
    assert(desk_expression_should_show(&model,DESK_DEVICE_IDLE,true,true,26000,51000));
    config.rearm_on_wake=false;desk_expression_config_set(&config);
    assert(desk_expression_should_show(&model,DESK_DEVICE_LISTENING,true,true,27000,52000));
    desk_expression_model_dismiss(&model);
    assert(!desk_expression_should_show(&model,DESK_DEVICE_LISTENING,true,true,28000,53000));
    strcpy(config.listening,"invalid");assert(!desk_expression_config_valid(&config));
    free(data);
    puts("PASS expression: 15 s idle boundary, touch/hold reset, dialogue retention, no wake reentry, camera/busy priority, timer rollover, config compatibility, 21 emotions, asset corruption");
}
'''


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", required=True)
    args = parser.parse_args()
    env = os.environ.copy()
    env["PATH"] = str(Path(args.cc).parent) + os.pathsep + env["PATH"]
    with tempfile.TemporaryDirectory(prefix="desk-expression-") as directory:
        source = Path(directory) / "test.c"
        binary = Path(directory) / "test.exe"
        source.write_text(SOURCE, encoding="utf-8")
        component = ROOT / "managed_components/78__xiaozhi-fonts"
        subprocess.run([args.cc,"-std=gnu17","-Wall","-Wextra","-Werror","-I",str(ROOT/"main/App"),
                        "-I",str(component/"include"),str(source),
                        str(ROOT/"main/App/desk_companion_expression_model.c"),
                        str(component/"src/noto_emoji.c"),"-o",str(binary)],check=True,env=env)
        subprocess.run([str(binary),str(ROOT/"build/expression_assets.bin")],check=True,env=env)
