#include "heap_lens_fixtures/cpython_runtime.hpp"

#include <fstream>
#include <sstream>
#include <stdexcept>

namespace heap_lens_fixtures {

PyInterpreter::PyInterpreter() {
    Py_Initialize();
}

PyInterpreter::~PyInterpreter() {
    Py_FinalizeEx();
}

PyObjectRef PyInterpreter::execModuleFromFile(const std::string& path, const std::string& moduleName) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot open fixture script: " + path);
    }
    std::ostringstream buf;
    buf << in.rdbuf();
    const std::string source = buf.str();

    PyObjectRef code(Py_CompileString(source.c_str(), path.c_str(), Py_file_input));
    if (!code) {
        PyErr_Print();
        throw std::runtime_error("failed to compile fixture script: " + path);
    }
    PyObjectRef module(PyImport_ExecCodeModule(moduleName.c_str(), code.get()));
    if (!module) {
        PyErr_Print();
        throw std::runtime_error("failed to exec fixture script: " + path);
    }
    return module;
}

} // namespace heap_lens_fixtures
