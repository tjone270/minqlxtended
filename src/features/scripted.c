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

#include <string.h>

#include "engine/game.h"
#include "profile.h"
#include "python/python_objects.h"
#include "scripted.h"
#include "server/dllmain.h"

enum {
    SCR_THINK,
    SCR_REACHED,
    SCR_BLOCKED,
    SCR_TOUCH,
    SCR_USE,
    SCR_PAIN,
    SCR_DIE,
    SCR_KINDS,
};

// One slot per entity and kind. A slot is only called while the entity's field still holds our
// C function, so one left behind by a freed entity is never run. All access is under the GIL.
static PyObject* scripts[MAX_GENTITIES][SCR_KINDS];
static int stored;
static int last_sweep;

static void** Field(gentity_t* ent, int kind) {
    switch (kind) {
    case SCR_THINK:
        return (void**)&ent->think;
    case SCR_REACHED:
        return (void**)&ent->reached;
    case SCR_BLOCKED:
        return (void**)&ent->blocked;
    case SCR_TOUCH:
        return (void**)&ent->touch;
    case SCR_USE:
        return (void**)&ent->use;
    case SCR_PAIN:
        return (void**)&ent->pain;
    default:
        return (void**)&ent->die;
    }
}

static void Drop(int entity, int kind) {
    if (scripts[entity][kind]) {
        Py_CLEAR(scripts[entity][kind]);
        stored--;
    }
}

// Hands the exception to the package's handler, which writes it to the log with its traceback.
static void LogException(void) {
    PyObject* exc = PyErr_GetRaisedException();
    if (!exc) {
        return;
    }

    PyObject* tb     = PyException_GetTraceback(exc);
    PyObject* module = PyImport_ImportModule("minqlxtended");
    PyObject* result = NULL;
    if (module) {
        result = PyObject_CallMethod(module, "handle_exception", "OOO", (PyObject*)Py_TYPE(exc), exc,
                                     tb ? tb : Py_None);
    }
    if (!result) {
        PyErr_Clear();
        PyErr_SetRaisedException(Py_NewRef(exc));
        PyErr_WriteUnraisable(NULL);
    }

    Py_XDECREF(result);
    Py_XDECREF(module);
    Py_XDECREF(tb);
    Py_DECREF(exc);
}

static PyObject* EntityArg(gentity_t* ent) {
    if (!ent || !g_entities || ent < g_entities || ent >= g_entities + MAX_GENTITIES) {
        return Py_NewRef(Py_None);
    }
    return PyMinqlxtended_MakeEntity((int)(ent - g_entities));
}

// Calls the entity's function with `argv`, taking over its references. A function that raises
// is dropped, so a broken think can't fill the log every frame. The C function stays in the
// field and does nothing from then on: the game calls die without checking it for NULL.
static void Run(gentity_t* self, int kind, PyObject** argv, Py_ssize_t argc) {
    int entity   = (int)(self - g_entities);
    PyObject* fn = Py_XNewRef(scripts[entity][kind]);
    int ok       = fn != NULL;

    for (Py_ssize_t i = 0; i < argc; i++) {
        if (!argv[i]) {
            ok = 0;
        }
    }

    if (ok) {
        PyObject* result = PyObject_Vectorcall(fn, argv, (size_t)argc, NULL);
        if (!result) {
            DebugPrint("An entity script on entity %d raised and was removed.\n", entity);
            LogException();
            if (scripts[entity][kind] == fn) {
                Drop(entity, kind);
            }
        }
        Py_XDECREF(result);
    }

    for (Py_ssize_t i = 0; i < argc; i++) {
        Py_XDECREF(argv[i]);
    }
    Py_XDECREF(fn);
}

#define SCRIPT_ENTER()                             \
    if (!g_entities) {                             \
        return;                                    \
    }                                              \
    PROF_BEGIN(t_gil);                             \
    PyGILState_STATE gstate = PyGILState_Ensure(); \
    PROF_END(PROF_GIL_WAIT, t_gil);                \
    PROF_BEGIN(t_work)

#define SCRIPT_LEAVE()               \
    PROF_END(PROF_SCRIPTED, t_work); \
    DispatcherRelease(gstate)

static void Scripted_Think(gentity_t* self) {
    SCRIPT_ENTER();
    PyObject* argv[] = {EntityArg(self)};
    Run(self, SCR_THINK, argv, 1);
    SCRIPT_LEAVE();
}

static void Scripted_Reached(gentity_t* self) {
    SCRIPT_ENTER();
    PyObject* argv[] = {EntityArg(self)};
    Run(self, SCR_REACHED, argv, 1);
    SCRIPT_LEAVE();
}

static void Scripted_Blocked(gentity_t* self, gentity_t* other) {
    SCRIPT_ENTER();
    PyObject* argv[] = {EntityArg(self), EntityArg(other)};
    Run(self, SCR_BLOCKED, argv, 2);
    SCRIPT_LEAVE();
}

static void Scripted_Touch(gentity_t* self, gentity_t* other) {
    SCRIPT_ENTER();
    PyObject* argv[] = {EntityArg(self), EntityArg(other)};
    Run(self, SCR_TOUCH, argv, 2);
    SCRIPT_LEAVE();
}

static void Scripted_Use(gentity_t* self, gentity_t* other, gentity_t* activator) {
    SCRIPT_ENTER();
    PyObject* argv[] = {EntityArg(self), EntityArg(other), EntityArg(activator)};
    Run(self, SCR_USE, argv, 3);
    SCRIPT_LEAVE();
}

static void Scripted_Pain(gentity_t* self, gentity_t* attacker, int damage) {
    SCRIPT_ENTER();
    PyObject* argv[] = {EntityArg(self), EntityArg(attacker), PyLong_FromLong(damage)};
    Run(self, SCR_PAIN, argv, 3);
    SCRIPT_LEAVE();
}

static void Scripted_Die(gentity_t* self, gentity_t* inflictor, gentity_t* attacker, int damage, int mod) {
    SCRIPT_ENTER();
    PyObject* argv[] = {EntityArg(self), EntityArg(inflictor), EntityArg(attacker), PyLong_FromLong(damage),
                        PyLong_FromLong(mod)};
    Run(self, SCR_DIE, argv, 5);
    SCRIPT_LEAVE();
}

static const struct {
    const char* name;
    void* stub;
} kinds[SCR_KINDS] = {
    [SCR_THINK]   = {"think", (void*)Scripted_Think},
    [SCR_REACHED] = {"reached", (void*)Scripted_Reached},
    [SCR_BLOCKED] = {"blocked", (void*)Scripted_Blocked},
    [SCR_TOUCH]   = {"touch", (void*)Scripted_Touch},
    [SCR_USE]     = {"use", (void*)Scripted_Use},
    [SCR_PAIN]    = {"pain", (void*)Scripted_Pain},
    [SCR_DIE]     = {"die", (void*)Scripted_Die},
};

static int KindOf(const char* name) {
    for (int kind = 0; kind < SCR_KINDS; kind++) {
        if (!strcmp(kinds[kind].name, name)) {
            return kind;
        }
    }
    return -1;
}

void* Scripted_Assign(int entity, const char* name, PyObject* fn) {
    int kind = KindOf(name);
    if (kind < 0 || entity < 0 || entity >= MAX_GENTITIES) {
        return NULL;
    }

    if (!scripts[entity][kind]) {
        stored++;
    }
    Py_XSETREF(scripts[entity][kind], Py_NewRef(fn));
    return kinds[kind].stub;
}

PyObject* Scripted_Lookup(int entity, const char* name, void* current) {
    int kind = KindOf(name);
    if (kind < 0 || entity < 0 || entity >= MAX_GENTITIES || current != kinds[kind].stub) {
        return NULL;
    }
    return scripts[entity][kind];
}

void Scripted_Forget(int entity, const char* name) {
    int kind = KindOf(name);
    if (kind >= 0 && entity >= 0 && entity < MAX_GENTITIES) {
        Drop(entity, kind);
    }
}

void Scripted_Frame(void) {
    if (!stored || !g_entities || !level || level->time - last_sweep < 1000) {
        return;
    }
    last_sweep = level->time;

    PyGILState_STATE gstate = PyGILState_Ensure();
    for (int entity = 0; entity < MAX_GENTITIES && stored; entity++) {
        for (int kind = 0; kind < SCR_KINDS; kind++) {
            if (scripts[entity][kind] && *Field(&g_entities[entity], kind) != kinds[kind].stub) {
                Drop(entity, kind);
            }
        }
    }
    DispatcherRelease(gstate);
}

void Scripted_Clear(void) {
    last_sweep = 0;
    if (!stored) {
        return;
    }

    PyGILState_STATE gstate = PyGILState_Ensure();
    for (int entity = 0; entity < MAX_GENTITIES; entity++) {
        for (int kind = 0; kind < SCR_KINDS; kind++) {
            Drop(entity, kind);
        }
    }
    DispatcherRelease(gstate);
}
