"""编译实际 OTA 策略模型，检查版本、板型、资源、容量与 HTTPS 来源约束。"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "desk_companion_ota_model.h"
static desk_ota_manifest_t good = {
 .version="1.10.0", .url="https://example.test:9443/firmware/1.10.0.bin",
 .sha256="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
 .board="desk_companion_s3", .chip="esp32s3", .size=4000000, .assets_version=1,.schema=1};
static bool valid(desk_ota_manifest_t *m) {
 return desk_ota_manifest_valid(m,"1.9.0","desk_companion_s3","esp32s3",1,6*1024*1024,"https://example.test:9443/xiaozhi/hybrid/ota/");
}
int main(void) {
 uint32_t numbers[3];
 const char *bad[]={"", "git-dirty", "1.0", "1.0.0.0", "01.0.0", "1..0", "-1.0.0", "1.0.0-rc1", "9999999.0.0"};
 for(unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);++i) assert(!desk_ota_version_parse(bad[i],numbers));
 assert(desk_ota_version_parse("1.10.0",numbers));
 assert(desk_ota_version_compare("1.10.0","1.9.0")>0);
 assert(desk_ota_version_compare("1.0.0","2.0.0")<0);
 assert(valid(&good));
 desk_ota_manifest_t m=good;
 strcpy(m.url,"http://example.test:9443/firmware.bin");assert(!valid(&m));
 m=good;strcpy(m.url,"https://example.test:9443.evil.test/firmware.bin");assert(!valid(&m));
 m=good;strcpy(m.url,"https://example.test:9443@evil.test/firmware.bin");assert(!valid(&m));
 m=good;strcpy(m.url,"https://example.test:9443/firmware.bin#suffix");assert(!valid(&m));
 m=good;strcpy(m.version,"1.9.0");assert(!valid(&m));
 m=good;strcpy(m.board,"another_board");assert(!valid(&m));
 m=good;strcpy(m.chip,"esp32");assert(!valid(&m));
 m=good;m.assets_version=2;assert(!valid(&m));
 m=good;m.size=6*1024*1024+1;assert(!valid(&m));
 m=good;m.size=287;assert(!valid(&m));
 m=good;m.schema=0;assert(!valid(&m));
 m=good;m.sha256[0]='g';assert(!valid(&m));
 m=good;memset(m.version,'x',sizeof(m.version));assert(!valid(&m));
 assert(desk_ota_retry_delay_ms(1)==60000 && desk_ota_retry_delay_ms(2)==300000);
 assert(desk_ota_retry_delay_ms(99)==3600000);
 puts("PASS OTA model: numeric versions, no reinstall/downgrade, strict schema/board/chip/assets/size/hash, HTTPS same origin, bounded backoff");
}
'''

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="C:/msys64/ucrt64/bin/gcc.exe")
    args = parser.parse_args()
    env = os.environ.copy()
    env["PATH"] = str(Path(args.cc).parent) + os.pathsep + env["PATH"]
    with tempfile.TemporaryDirectory(prefix="desk-ota-") as directory:
        source = Path(directory) / "test.c"
        executable = source.with_suffix(".exe")
        source.write_text(SOURCE, encoding="utf-8")
        subprocess.run([args.cc, "-std=c17", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "main/App"),
                        "-I", str(ROOT / "main/Impl"), str(source), str(ROOT / "main/App/desk_companion_ota_model.c"),
                        "-o", str(executable)], env=env, check=True)
        subprocess.run([str(executable)], env=env, check=True)
