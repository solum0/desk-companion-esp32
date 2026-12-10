#include "project_json.h"
#include <stdbool.h>

cJSON *project_json_parse(const char *text, size_t length)
{
    if (text == NULL || length == 0 || length > 2048)
    {
        return NULL;
    }
    unsigned depth = 0;
    bool quoted = false;
    bool escaped = false;
    for (size_t i = 0; i < length; ++i)
    {
        char ch = text[i];
        if (ch == '\0')
        {
            return NULL;
        }
        if (quoted)
        {
            if (escaped)
            {
                escaped = false;
            }
            else if (ch == '\\')
            {
                escaped = true;
            }
            else if (ch == '"')
            {
                quoted = false;
            }
        }
        else if (ch == '"')
        {
            quoted = true;
        }
        else if (ch == '{' || ch == '[')
        {
            if (++depth > 16)
            {
                return NULL;
            }
        }
        else if (ch == '}' || ch == ']')
        {
            if (depth == 0)
            {
                return NULL;
            }
            --depth;
        }
    }
    const char *end = NULL;
    cJSON *json = cJSON_ParseWithLengthOpts(text, length, &end, false);
    if (json == NULL)
    {
        return NULL;
    }
    while (end < text + length && (*end == ' ' || *end == '\n' || *end == '\r' || *end == '\t'))
    {
        ++end;
    }
    if (end != text + length)
    {
        cJSON_Delete(json);
        return NULL;
    }
    return json;
}
