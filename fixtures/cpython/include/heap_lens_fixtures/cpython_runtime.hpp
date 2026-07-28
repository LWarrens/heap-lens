#pragma once

#include <Python.h>

#include <string>

#include "heap_lens_fixtures/cpython_refs.hpp"

namespace heap_lens_fixtures {

// RAII embedding of a single-threaded CPython interpreter. The thread that
// constructs this holds the GIL for the interpreter's entire lifetime --
// this fixture never spawns Python-level threads and never releases the
// GIL, so no explicit GIL management is needed anywhere else in the
// fixture.
class PyInterpreter {
public:
    PyInterpreter();
    ~PyInterpreter();

    PyInterpreter(const PyInterpreter&) = delete;
    PyInterpreter& operator=(const PyInterpreter&) = delete;

    // Compiles and executes the .py file at path as a module named
    // moduleName, returning the resulting module object. The caller should
    // keep the returned ref alive for as long as any Address derived from
    // its globals is still being walked: the module's __dict__ is what
    // keeps the whole fixture object graph (including the deliberate
    // cycle) alive without any gc interaction.
    PyObjectRef execModuleFromFile(const std::string& path, const std::string& moduleName);
};

} // namespace heap_lens_fixtures
