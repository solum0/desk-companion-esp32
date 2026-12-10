"""实际字体回调的位图、stride、边界与 LVGL 9 返回对象回归。"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PRELUDE = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { int unused; } lv_font_t;
#define LV_FONT_GLYPH_FORMAT_A1 1
typedef struct { const lv_font_t *resolved_font; unsigned adv_w,box_w,box_h,format; union { uint32_t index; } gid; } lv_font_glyph_dsc_t;
typedef struct { struct { unsigned w,h,stride; } header; unsigned data_size; uint8_t *data; } lv_draw_buf_t;
static const uint8_t *reminder_cjk_start;
'''
TEST = r'''
int main(int argc,char **argv) {
 assert(argc==2); FILE *file=fopen(argv[1],"rb"); assert(file);
 const unsigned count=64+20992+240; uint8_t *packed=malloc(count*32); assert(packed);
 assert(fread(packed,32,count,file)==count); assert(fgetc(file)==EOF); fclose(file);
 reminder_cjk_start=packed; lv_font_t font={0}; lv_font_glyph_dsc_t glyph;
 uint8_t storage[352]; lv_draw_buf_t buffer={{16,16,20},320,storage+16};
 for(unsigned index=0;index<count;index++) {
  unsigned code=index<64 ? 0x3000+index : index<64+20992 ? 0x4e00+index-64 : 0xff00+index-64-20992;
  assert(reminder_glyph_descriptor(&font,&glyph,code,0)); assert(glyph.gid.index==index);
  assert(glyph.resolved_font==&font && glyph.box_w==16 && glyph.box_h==16);
  memset(storage,0xa5,sizeof(storage)); assert(reminder_glyph_bitmap(&glyph,&buffer)==&buffer);
  for(unsigned row=0;row<16;row++) {
   for(unsigned col=0;col<16;col++) assert(buffer.data[row*20+col]==((packed[index*32+row*2+col/8] & (0x80>>(col%8))) ? 255 : 0));
   for(unsigned col=16;col<20;col++) assert(buffer.data[row*20+col]==0xa5);
  }
  for(unsigned i=0;i<16;i++) assert(storage[i]==0xa5 && storage[336+i]==0xa5);
 }
 assert(!reminder_glyph_descriptor(&font,&glyph,'A',0));
 assert(!reminder_glyph_descriptor(&font,&glyph,0x3040,0));
 assert(!reminder_glyph_bitmap(NULL,&buffer)); assert(!reminder_glyph_bitmap(&glyph,NULL));
 glyph.gid.index=count; assert(!reminder_glyph_bitmap(&glyph,&buffer)); glyph.gid.index=0;
 buffer.data_size=319; assert(!reminder_glyph_bitmap(&glyph,&buffer)); buffer.data_size=320;
 buffer.header.stride=15; assert(!reminder_glyph_bitmap(&glyph,&buffer)); buffer.header.stride=20;
 buffer.data=NULL; assert(!reminder_glyph_bitmap(&glyph,&buffer));
 free(packed); puts("PASS reminder font: all 21296 glyphs, A1-to-A8, LVGL draw-buffer return, padded stride, guards, invalid input");
}
'''

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    font = (ROOT / "main/App/desk_companion_reminder_font.c").read_text(encoding="utf-8")
    callbacks = font[font.index("static bool reminder_glyph_descriptor"):font.index("const lv_font_t desk_reminder_font =")]
    env = os.environ.copy()
    env["PATH"] = str(Path(args.cc).resolve().parent) + os.pathsep + env["PATH"]
    with tempfile.TemporaryDirectory(prefix="reminder-font-") as temp:
        source = Path(temp) / "test.c"
        binary = Path(temp) / "test.exe"
        source.write_text(PRELUDE + callbacks + TEST, encoding="utf-8")
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", str(source), "-o", str(binary)], check=True, env=env)
        subprocess.run([str(binary), str(ROOT / "main/assets/reminder_cjk.bin")], check=True, env=env)

if __name__ == "__main__":
    main()
