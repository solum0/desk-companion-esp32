"""编译实际 MCP 参数解析和小智同步适配函数，模拟其 SDK/网络边界。"""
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
#include <stdatomic.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_INVALID_ARG 1
#define ESP_ERR_NO_MEM 2
#define ESP_ERR_NOT_FOUND 3
#define ESP_ERR_INVALID_SIZE 4
#define ESP_LOGE(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define ESP_RETURN_ON_FALSE(x,e,...) do { if (!(x)) return e; } while (0)
static const char *TAG = "host";
typedef enum { ESP_MCP_PROPERTY_TYPE_BOOLEAN, ESP_MCP_PROPERTY_TYPE_INTEGER,
 ESP_MCP_PROPERTY_TYPE_FLOAT, ESP_MCP_PROPERTY_TYPE_STRING,
 ESP_MCP_PROPERTY_TYPE_ARRAY, ESP_MCP_PROPERTY_TYPE_OBJECT } esp_mcp_property_type_t;
typedef struct {
 const char *name; esp_mcp_property_type_t type;
 union { bool bool_value; int int_value; float float_value; const char *string_value; } default_value;
 bool has_default_value; int min_value,max_value; bool has_range;
} esp_mcp_property_t;
typedef struct { cJSON *values; } esp_mcp_property_list_t;
typedef struct { esp_mcp_property_list_t *list; void *arg; bool has_error; } esp_mcp_property_foreach_ctx_t;
typedef struct { const char *name; cJSON *value; } host_property_t;
static host_property_t host_prop;
static esp_mcp_property_t *host_create(const char *name, cJSON *value) {
 host_prop = (host_property_t){name,value}; return (esp_mcp_property_t *)&host_prop;
}
#define esp_mcp_property_create_with_bool(n,v) host_create(n,cJSON_CreateBool(v))
#define esp_mcp_property_create_with_int(n,v) host_create(n,cJSON_CreateNumber(v))
#define esp_mcp_property_create_with_float(n,v) host_create(n,cJSON_CreateNumber(v))
#define esp_mcp_property_create_with_string(n,v) host_create(n,cJSON_CreateString(v))
#define esp_mcp_property_create_with_array(n,v) host_create(n,cJSON_Parse(v))
#define esp_mcp_property_create_with_object(n,v) host_create(n,cJSON_Parse(v))
static esp_err_t esp_mcp_property_list_add_property(esp_mcp_property_list_t *list, esp_mcp_property_t *p) {
 host_property_t *prop = (host_property_t *)p;
 cJSON_AddItemToObject(list->values, prop->name, prop->value); return ESP_OK;
}
static void esp_mcp_property_destroy(esp_mcp_property_t *p) { cJSON_Delete(((host_property_t *)p)->value); }
typedef void *esp_mcp_mgr_handle_t;
typedef struct { esp_mcp_mgr_handle_t handle; void *transport_handle; } esp_xiaozhi_mcp_item_t;
static esp_xiaozhi_mcp_item_t host_item = {(void *)1,(void *)2};
static atomic_uint s_request_sequence;
static unsigned host_requests,host_freed,host_sent;
static char host_ids[8][40];
static char *host_last_response;
static esp_xiaozhi_mcp_item_t *esp_xiaozhi_mcp_get_item_by_mgr_handle(void *h) {
 return h == host_item.handle ? &host_item : NULL;
}
static esp_err_t esp_mcp_mgr_req_handle(void *h,const char *ep,const uint8_t *input,uint16_t len,uint8_t **out,uint16_t *outlen) {
 (void)h; (void)ep; cJSON *req = cJSON_ParseWithLength((const char *)input,len); assert(req);
 cJSON *id = cJSON_GetObjectItem(req,"id"); assert(cJSON_IsString(id));
 for (unsigned i=0;i<host_requests;i++) assert(strcmp(host_ids[i],id->valuestring));
 snprintf(host_ids[host_requests++],40,"%s",id->valuestring);
 cJSON *resp = cJSON_CreateObject(); cJSON_AddItemToObject(resp,"id",cJSON_Duplicate(id,1));
 bool fail = !strcmp(cJSON_GetObjectItem(req,"method")->valuestring,"bad");
 cJSON_AddStringToObject(resp,fail ? "error" : "result",fail ? "Invalid params" : "ok");
 *out = (uint8_t *)cJSON_PrintUnformatted(resp); *outlen = strlen((char *)*out);
 cJSON_Delete(req); cJSON_Delete(resp); return fail ? ESP_ERR_INVALID_ARG : ESP_OK;
}
static void esp_mcp_mgr_req_destroy_response(void *h,uint8_t *out) { (void)h; cJSON_free(out); host_freed++; }
static esp_err_t esp_xiaozhi_transport_send_text(void *h,const char *text) {
 (void)h; free(host_last_response); host_last_response=strdup(text); host_sent++; return ESP_OK;
}
static const char *esp_err_to_name(int error) { (void)error; return "host"; }
'''
TESTS = r'''
static int parse_prop(esp_mcp_property_t *property,const char *input,cJSON **output) {
 esp_mcp_property_list_t list = {cJSON_CreateObject()}; cJSON *args = input ? cJSON_Parse(input) : NULL;
 esp_mcp_property_foreach_ctx_t ctx = {&list,args,false};
 int ret = esp_mcp_tool_args_cb(property,&ctx); assert(ctx.has_error == (ret != ESP_OK));
 cJSON_Delete(args); *output=list.values; return ret;
}
static void bridge(const char *method,const char *id,bool error) {
 char req[160]; snprintf(req,sizeof(req),"{\"jsonrpc\":\"2.0\",\"method\":\"%s\",\"id\":%s}",method,id);
 assert(esp_xiaozhi_mcp_handle_message((void *)1,"mcp",req,strlen(req),"session") == ESP_OK);
 cJSON *outer=cJSON_Parse(host_last_response), *payload=cJSON_GetObjectItem(outer,"payload");
 cJSON *expected=cJSON_Parse(id); assert(cJSON_Compare(expected,cJSON_GetObjectItem(payload,"id"),true));
 assert(cJSON_HasObjectItem(payload,error ? "error" : "result")); cJSON_Delete(expected); cJSON_Delete(outer);
}
int main(void) {
 cJSON *out; esp_mcp_property_t p = {.name="alarm",.type=ESP_MCP_PROPERTY_TYPE_BOOLEAN,.has_default_value=true};
 assert(parse_prop(&p,"{}",&out)==ESP_OK); assert(cJSON_IsFalse(cJSON_GetObjectItem(out,"alarm"))); cJSON_Delete(out);
 assert(parse_prop(&p,"{\"alarm\":true}",&out)==ESP_OK); assert(cJSON_IsTrue(cJSON_GetObjectItem(out,"alarm"))); cJSON_Delete(out);
 assert(parse_prop(&p,"{\"alarm\":\"true\"}",&out)==ESP_ERR_INVALID_ARG); cJSON_Delete(out);
 assert(parse_prop(&p,"{\"alarm\":null}",&out)==ESP_ERR_INVALID_ARG); cJSON_Delete(out);
 p=(esp_mcp_property_t){.name="repeat",.type=ESP_MCP_PROPERTY_TYPE_STRING,.has_default_value=true,.default_value.string_value="once"};
 assert(parse_prop(&p,NULL,&out)==ESP_OK); assert(!strcmp(cJSON_GetObjectItem(out,"repeat")->valuestring,"once")); cJSON_Delete(out);
 p.has_default_value=false; assert(parse_prop(&p,"{}",&out)==ESP_ERR_INVALID_ARG); cJSON_Delete(out);
 p=(esp_mcp_property_t){.name="seconds",.type=ESP_MCP_PROPERTY_TYPE_INTEGER,.has_default_value=true,.default_value.int_value=600,.has_range=true,.min_value=1,.max_value=86400};
 assert(parse_prop(&p,"{}",&out)==ESP_OK); assert(cJSON_GetObjectItem(out,"seconds")->valueint==600); cJSON_Delete(out);
 const char *bad[]={"{\"seconds\":0}","{\"seconds\":86401}","{\"seconds\":30.5}","{\"seconds\":2147483648}","{\"seconds\":\"30\"}"};
 for(unsigned i=0;i<sizeof(bad)/sizeof(*bad);i++) { assert(parse_prop(&p,bad[i],&out)==ESP_ERR_INVALID_ARG); cJSON_Delete(out); }
 bridge("initialize","1",false); bridge("tools/list","2",false);
 bridge("tools/call","1",false); bridge("tools/call","2",false);
 bridge("bad","\"request-string\"",true); assert(host_sent==5 && host_freed==5);
 free(host_last_response); puts("PASS MCP compatibility: defaults, required/type/range checks, reused IDs, numeric/string response IDs, error forwarding/release");
}
'''

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    engine = (ROOT / "components/espressif__mcp-c-sdk/src/esp_mcp_engine.c").read_text(encoding="utf-8")
    callback = engine[engine.index("static esp_err_t esp_mcp_tool_args_cb("):engine.index("static void esp_mcp_make_task_id(")]
    adapter = (ROOT / "components/espressif__esp_xiaozhi/src/esp_xiaozhi_mcp.c").read_text(encoding="utf-8")
    bridge_fn = adapter[adapter.index("esp_err_t esp_xiaozhi_mcp_handle_message("):adapter.index("esp_err_t esp_xiaozhi_mcp_get_handle(")]
    cjson = ROOT / "managed_components/espressif__cjson/cJSON"
    env = os.environ.copy()
    env["PATH"] = str(Path(args.cc).resolve().parent) + os.pathsep + env["PATH"]
    with tempfile.TemporaryDirectory(prefix="mcp-compat-") as temp:
        source = Path(temp) / "test.c"
        binary = Path(temp) / "test.exe"
        source.write_text(PRELUDE + callback + bridge_fn + TESTS, encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-Wall", "-Wextra", "-I", str(cjson), str(source), str(cjson / "cJSON.c"), "-o", str(binary)], check=True, env=env)
        subprocess.run([str(binary)], check=True, env=env)

if __name__ == "__main__":
    main()
