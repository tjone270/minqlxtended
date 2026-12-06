/*
Copyright (C) 2026 Thomas Jones <me@thomasjones.id.au>

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

// First, ahead of any system header: Python.h sets _POSIX_C_SOURCE and _XOPEN_SOURCE.
#include "python/pyminqlxtended.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "common.h"
#include "map_entities.h"

// The game's limits (G_ParseSpawnVars). Going over any of them is a G_Error, which drops the
// server back to the console, so an edit that would is refused whole.
#define TOKEN_CHARS 1024
#define ENTITY_KEYS 64
#define ENTITY_CHARS 4096

typedef int(__cdecl* get_token_ptr)(char* buffer, int size);

typedef struct {
    char** items;
    int count;
    int size;
} tokens_t;

static tokens_t serving;
static int next_token;
static void** hooked_entry;
static get_token_ptr real_get_token;

static void Tokens_Free(tokens_t* t) {
    for (int i = 0; i < t->count; i++) {
        free(t->items[i]);
    }
    free(t->items);
    memset(t, 0, sizeof(*t));
}

static int Tokens_Push(tokens_t* t, const char* text) {
    if (t->count == t->size) {
        int size     = t->size ? t->size * 2 : 4096;
        char** items = realloc(t->items, (size_t)size * sizeof(*items));
        if (!items) {
            return 0;
        }
        t->items = items;
        t->size  = size;
    }

    char* copy = strdup(text);
    if (!copy) {
        return 0;
    }
    t->items[t->count++] = copy;
    return 1;
}

// What the game calls in place of the engine's trap_GetEntityToken while it spawns.
static int __cdecl Serve(char* buffer, int size) {
    if (size <= 0) {
        return 0;
    }
    if (next_token >= serving.count) {
        buffer[0] = '\0';
        return 0;
    }

    strncpy(buffer, serving.items[next_token++], (size_t)size - 1);
    buffer[size - 1] = '\0';
    return 1;
}

// Latin-1 both ways, so bytes the map holds come back out unchanged.
static PyObject* ToList(const tokens_t* t) {
    PyObject* list = PyList_New(0);
    int i          = 0;

    while (list && i < t->count) {
        if (strcmp(t->items[i++], "{")) {
            goto malformed;
        }

        PyObject* entity = PyDict_New();
        if (!entity || PyList_Append(list, entity)) {
            Py_XDECREF(entity);
            Py_CLEAR(list);
            break;
        }
        Py_DECREF(entity); // the list holds it

        while (i < t->count && strcmp(t->items[i], "}")) {
            if (i + 1 >= t->count) {
                goto malformed;
            }
            PyObject* value = PyUnicode_DecodeLatin1(t->items[i + 1], (Py_ssize_t)strlen(t->items[i + 1]), NULL);
            PyObject* key   = PyUnicode_DecodeLatin1(t->items[i], (Py_ssize_t)strlen(t->items[i]), NULL);
            // The game reads the first of a repeated key.
            int failed = !key || !value || !PyDict_SetDefault(entity, key, value);
            Py_XDECREF(key);
            Py_XDECREF(value);
            if (failed) {
                Py_CLEAR(list);
                break;
            }
            i += 2;
        }
        if (list && i++ >= t->count) {
            goto malformed; // no closing brace
        }
    }
    return list;

malformed:
    Py_XDECREF(list);
    return NULL;
}

// One key or value as a token. 0 with `why` set when the game would not take it.
static int PushText(tokens_t* out, PyObject* obj, int* chars, const char** why) {
    // A str as it is, and a plain number through str(). Nothing else, so no code of the
    // handler's runs while its dict is being walked.
    PyObject* text;
    if (PyUnicode_Check(obj)) {
        text = Py_NewRef(obj);
    } else if (PyLong_CheckExact(obj) || PyFloat_CheckExact(obj)) {
        text = PyObject_Str(obj);
    } else {
        *why = "a key or value is neither a str nor a number";
        return 0;
    }
    PyObject* bytes = text ? PyUnicode_AsLatin1String(text) : NULL;
    Py_XDECREF(text);
    if (!bytes) {
        PyErr_Clear();
        *why = "a key or value has characters outside Latin-1";
        return 0;
    }

    const char* s = PyBytes_AS_STRING(bytes);
    size_t len    = (size_t)PyBytes_GET_SIZE(bytes);
    int ok        = 0;
    if (strlen(s) != len) {
        *why = "a key or value holds a NUL";
    } else if (s[0] == '}') {
        *why = "a key or value starts with }, which the game reads as the end of the entity";
    } else if (len >= TOKEN_CHARS) {
        *why = "a key or value is 1024 characters or longer";
    } else if (!Tokens_Push(out, s)) {
        *why = "out of memory";
    } else {
        *chars += (int)len + 1;
        ok = 1;
    }
    Py_DECREF(bytes);
    return ok;
}

// The handler's list as tokens. 0 with `why` set when the game would reject it.
static int FromList(PyObject* list, tokens_t* out, const char** why) {
    if (!PyList_Check(list) || PyList_GET_SIZE(list) == 0) {
        *why = "it must be a list with the worldspawn entity first";
        return 0;
    }

    for (Py_ssize_t n = 0; n < PyList_GET_SIZE(list); n++) {
        PyObject* entity = PyList_GET_ITEM(list, n);
        if (!PyDict_Check(entity)) {
            *why = "every entity must be a dict";
            return 0;
        }
        if (PyDict_Size(entity) > ENTITY_KEYS) {
            *why = "an entity has more than 64 keys";
            return 0;
        }

        if (n == 0) {
            PyObject* classname = PyDict_GetItemString(entity, "classname"); // borrowed
            const char* name    = classname && PyUnicode_Check(classname) ? PyUnicode_AsUTF8(classname) : NULL;
            if (!name || strcasecmp(name, "worldspawn")) {
                PyErr_Clear();
                *why = "the first entity must be the worldspawn";
                return 0;
            }
        }

        if (!Tokens_Push(out, "{")) {
            *why = "out of memory";
            return 0;
        }

        PyObject* key;
        PyObject* value;
        Py_ssize_t pos = 0;
        int chars      = 0;
        while (PyDict_Next(entity, &pos, &key, &value)) {
            if (!PushText(out, key, &chars, why) || !PushText(out, value, &chars, why)) {
                return 0;
            }
        }
        if (chars > ENTITY_CHARS) {
            *why = "an entity's keys and values come to more than 4096 characters";
            return 0;
        }

        if (!Tokens_Push(out, "}")) {
            *why = "out of memory";
            return 0;
        }
    }
    return 1;
}

// Raises the event on the tokens in `serving` and swaps in the edited set if it is usable.
static void Dispatch(void) {
    PyGILState_STATE gstate = PyGILState_Ensure();

    PyObject* handler = Py_XNewRef(map_entities_handler);
    PyObject* list    = handler ? ToList(&serving) : NULL;
    if (handler && !list) {
        DebugPrint("WARNING: could not read the map's entities, so map_entities was not raised.\n");
    }

    PyObject* result = list ? PyObject_CallOneArg(handler, list) : NULL;
    if (result && result != Py_None) {
        tokens_t edited = {0};
        const char* why = NULL;
        if (FromList(result, &edited, &why)) {
            Tokens_Free(&serving);
            serving = edited;
        } else {
            Tokens_Free(&edited);
            DebugPrint("WARNING: the map_entities result was not used: %s. The map loads as it is.\n", why);
        }
    }

    Py_XDECREF(result);
    Py_XDECREF(list);
    Py_XDECREF(handler);
    DispatcherRelease(gstate);
}

void MapEntities_End(void) {
    if (hooked_entry) {
        *hooked_entry = (void*)real_get_token;
        hooked_entry  = NULL;
    }
    Tokens_Free(&serving);
    next_token = 0;
}

void MapEntities_Begin(void** entry) {
    // A G_Error inside the last G_InitGame jumps past MapEntities_End.
    MapEntities_End();

    if (!entry || !map_entities_handler) {
        return;
    }

    // Read everything the engine has. From here the game has to be served by us, since the
    // engine's read position is at the end.
    real_get_token = (get_token_ptr)*entry;
    char buffer[TOKEN_CHARS];
    while (real_get_token(buffer, sizeof(buffer))) {
        if (!Tokens_Push(&serving, buffer)) {
            DebugPrint("WARNING: out of memory reading the map's entities.\n");
            break;
        }
    }

    Dispatch();

    hooked_entry = entry;
    *entry       = (void*)Serve;
}
