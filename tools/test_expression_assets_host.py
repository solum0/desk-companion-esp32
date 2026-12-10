"""编译实际资源映射实现，验证 OTA 自检关闭后页面仍可读取映射。"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
STUB=r'''
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef int esp_err_t;
typedef unsigned esp_partition_mmap_handle_t;
typedef struct {size_t size;} esp_partition_t;
#define ESP_OK 0
#define ESP_PARTITION_TYPE_DATA 1
#define ESP_PARTITION_SUBTYPE_ANY 255
#define ESP_PARTITION_MMAP_DATA 0
const esp_partition_t *esp_partition_find_first(int type,int subtype,const char *name);
int esp_partition_mmap(const esp_partition_t *partition,size_t offset,size_t size,int memory,const void **data,esp_partition_mmap_handle_t *handle);
void esp_partition_munmap(esp_partition_mmap_handle_t handle);
const char *esp_err_to_name(int error);
'''
SOURCE=r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "esp_partition.h"
#include "desk_companion_expression_assets_port.h"
static int maps,unmaps;
static int error;
static bool missing;
static bool active;
static unsigned char data[16];
static esp_partition_t partition={sizeof(data)};
const esp_partition_t *esp_partition_find_first(int type,int subtype,const char *name)
{assert(type==1&&subtype==255&&!strcmp(name,"expression"));return missing?NULL:&partition;}
int esp_partition_mmap(const esp_partition_t *p,size_t offset,size_t size,int memory,const void **out,unsigned *handle)
{assert(p==&partition&&!offset&&size==sizeof(data)&&memory==0);if(error)return error;maps++;active=true;memcpy(data,"DXE1",4);*out=data;*handle=42;return 0;}
void esp_partition_munmap(unsigned handle)
{assert(active&&handle==42);unmaps++;active=false;memset(data,0xdd,sizeof(data));}
const char *esp_err_to_name(int e){(void)e;return "test";}
int main(void)
{
 const void *page,*diagnostic;size_t size;
 desk_expression_assets_close();assert(!unmaps);
 assert(desk_expression_assets_open(NULL,&size)==DESK_COMPANION_STATUS_INVALID_ARGUMENT);
 missing=true;assert(desk_expression_assets_open(&page,&size)==DESK_COMPANION_STATUS_NOT_FOUND);
 assert(page==NULL&&size==0);missing=false;
 error=1;assert(desk_expression_assets_open(&page,&size)==DESK_COMPANION_STATUS_IO);error=0;
 assert(desk_expression_assets_open(&page,&size)==0);assert(maps==1&&active);
 assert(desk_expression_assets_open(&diagnostic,&size)==0);assert(page==diagnostic&&maps==1);
 desk_expression_assets_close();assert(!unmaps&&active&&!memcmp(page,"DXE1",4));
 desk_expression_assets_close();assert(unmaps==1&&!active);
 desk_expression_assets_close();assert(unmaps==1);
 assert(desk_expression_assets_open(&page,&size)==0);assert(maps==2&&active);
 desk_expression_assets_close();assert(unmaps==2&&!active);
 puts("PASS expression assets: shared page/self-test mapping, paired release, failures, reopen");
}
'''


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('--cc',required=True)
    args=parser.parse_args()
    env=os.environ.copy()
    env['PATH']=str(Path(args.cc).parent)+os.pathsep+env['PATH']
    with tempfile.TemporaryDirectory() as folder:
        root=Path(folder)
        (root/'esp_partition.h').write_text(STUB)
        (root/'esp_log.h').write_text('#pragma once\n#define ESP_LOGI(tag,...) ((void)(tag))\n#define ESP_LOGE(tag,...) ((void)(tag))\n')
        (root/'test.c').write_text(SOURCE)
        exe=root/('test.exe' if os.name=='nt' else 'test')
        subprocess.run([args.cc,'-std=c11','-Wall','-Wextra','-Werror','-I'+str(root),
                        '-I'+str(ROOT/'main/Impl'),str(root/'test.c'),
                        str(ROOT/'main/Impl/desk_companion_expression_assets_port_esp32.c'),'-o',str(exe)],check=True,env=env)
        subprocess.run([str(exe)],check=True,env=env)


if __name__=='__main__':
    main()
