#pragma once

// Must be the first include in any translation unit that transitively
// includes this header -- CPython's own headers redefine feature-test
// macros that conflict if standard library headers are pulled in first.
#include <Python.h>

#include <utility>

namespace heap_lens_fixtures {

// Move-only RAII owner of a PyObject* reference (Py_XDECREF on destruction).
// Safe to hold null, e.g. after a failed attribute lookup or a
// PyIter_Next() that reached the end of iteration.
class PyObjectRef {
public:
    PyObjectRef() = default;
    explicit PyObjectRef(PyObject* obj) : obj_(obj) {}

    PyObjectRef(const PyObjectRef&) = delete;
    PyObjectRef& operator=(const PyObjectRef&) = delete;

    PyObjectRef(PyObjectRef&& other) noexcept : obj_(std::exchange(other.obj_, nullptr)) {}
    PyObjectRef& operator=(PyObjectRef&& other) noexcept {
        if (this != &other) {
            reset();
            obj_ = std::exchange(other.obj_, nullptr);
        }
        return *this;
    }

    ~PyObjectRef() { reset(); }

    PyObject* get() const { return obj_; }
    explicit operator bool() const { return obj_ != nullptr; }

    void reset() {
        Py_XDECREF(obj_);
        obj_ = nullptr;
    }

private:
    PyObject* obj_ = nullptr;
};

} // namespace heap_lens_fixtures
