cmake_minimum_required(VERSION 3.20)
project(heap_lens VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if (MSVC)
    add_compile_options(/W4 /permissive-)
else()
    add_compile_options(-Wall -Wextra)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# --- Per-component build options ------------------------------------------
# The engine always builds. Each fixture and the test suite are independently
# switchable so a downstream consumer (or a machine without a matching Python)
# can build just the library. BUILD_TESTING comes from include(CTest) below
# and gates the whole test tree by default, matching CMake convention.
option(HEAP_LENS_BUILD_TOY_FIXTURE "Build the toy C-struct fixture" ON)
option(HEAP_LENS_BUILD_CPYTHON_FIXTURE "Build the in-process CPython 3.13 ObjectModel fixture" OFF)
option(HEAP_LENS_BUILD_FOREIGN_PROCESS_FIXTURE
       "Build the genuinely-foreign-process toy fixture (Windows only: OpenProcess/ReadProcessMemory)" ${WIN32})
# Optional: an additional target process written in Go, proving the exact
# same ObjectModel/Transport pair decodes a graph built by a different
# language/runtime unchanged. Off by default since it needs a Go toolchain;
# auto-disables with a warning if HEAP_LENS_GO_EXECUTABLE can't be found.
option(HEAP_LENS_BUILD_FOREIGN_PROCESS_GO_FIXTURE
       "Build the optional Go-language foreign-process toy target (needs Go installed)" OFF)

# include(CTest) defines BUILD_TESTING (default ON) and calls
# enable_testing(); HEAP_LENS_BUILD_TESTS lets a consumer keep testing enabled
# globally while opting this project's tests out specifically.
include(CTest)
option(HEAP_LENS_BUILD_TESTS "Build test binaries" ${BUILD_TESTING})

# --- Engine core: transport-agnostic, object-model-agnostic, policy-agnostic.
# Fully header-only, including the domain-neutral Value type -- see the
# "Implementation" section of engine/include/heap_lens/value.hpp for why that
# type, despite being the one piece that *could* be compiled separately
# (it has no template parameter), is kept header-only anyway: adoption
# friction. Requiring a downstream consumer to build and link a compiled TU
# just for Value would break the "just #include and go" simplicity that's
# the rest of the public surface's whole appeal.
add_library(heap_lens_engine INTERFACE)
add_library(heap_lens::engine ALIAS heap_lens_engine)
# Exported/imported name is heap_lens::engine (not heap_lens::heap_lens_engine),
# so the in-tree ALIAS above and a downstream find_package() consumer refer to
# the target by the same tidy name.
set_target_properties(heap_lens_engine PROPERTIES EXPORT_NAME engine)
target_compile_features(heap_lens_engine INTERFACE cxx_std_20)
# BUILD_INTERFACE path is used from the source tree; INSTALL_INTERFACE path is
# used by a downstream find_package() consumer against the installed headers.
# No third_party/ here: CachingTransport's node map is a template parameter
# (NodeMap, see caching_transport.hpp) defaulted to std::unordered_map. A
# caller who wants a more cache-friendly open-addressing map (e.g.
# ankerl::unordered_dense::map) supplies it explicitly as the second
# template argument on their own include path -- this repo neither
# vendors, ships, nor references that dependency itself.
target_include_directories(heap_lens_engine INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/engine/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

# --- Toy C-struct fixture: a hand-built "foreign heap" plus a minimal
# ObjectModel/Transport pair, used to drive the unmodified engine. Also a
# dependency of the core test binary, so it is force-enabled when tests are on.
if (HEAP_LENS_BUILD_TOY_FIXTURE OR HEAP_LENS_BUILD_TESTS)
    add_library(heap_lens_toy_fixture STATIC
        fixtures/toy/src/toy_object_model.cpp
    )
    target_include_directories(heap_lens_toy_fixture PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/toy/include
    )
    target_link_libraries(heap_lens_toy_fixture PUBLIC heap_lens_engine)
endif()

# --- CPython 3.13 in-process fixture: decodes a real embedded interpreter's
# object graph via the public CPython C API (not raw struct offsets --
# there's no foreign process to read across here, since the fixture *is*
# the interpreter, so decoding through the C API is strictly simpler and
# more robust than reimplementing what the linked python313.dll already
# does correctly). Reuses fixtures/toy's InProcessTransport;
# gated behind an option so a machine without this exact Python install can
# disable it cleanly.
if (HEAP_LENS_BUILD_CPYTHON_FIXTURE)
    set(HEAP_LENS_PYTHON313_ROOT "C:/Users/me/AppData/Local/Programs/Python/Python313"
        CACHE PATH "CPython 3.13 install (include/, libs/, python313.dll)")

    find_package(Python3 3.13 EXACT QUIET COMPONENTS Development)
    if (Python3_FOUND)
        set(_hl_py_include ${Python3_INCLUDE_DIRS})
        set(_hl_py_lib ${Python3_LIBRARIES})
        set(_hl_py_dll_dir ${Python3_RUNTIME_LIBRARY_DIRS})
    else()
        message(STATUS "find_package(Python3 3.13 EXACT) not found; falling back to HEAP_LENS_PYTHON313_ROOT")
        set(_hl_py_include "${HEAP_LENS_PYTHON313_ROOT}/include")
        set(_hl_py_lib "${HEAP_LENS_PYTHON313_ROOT}/libs/python313.lib")
        set(_hl_py_dll_dir "${HEAP_LENS_PYTHON313_ROOT}")
    endif()
    # If MinGW ever rejects this MSVC-produced import lib directly (not
    # expected -- both toolchains target the same UCRT ABI on this
    # machine), regenerate a MinGW-native one and point HEAP_LENS_PYTHON313_ROOT's
    # libs/python313.lib at it instead:
    #   gendef "${HEAP_LENS_PYTHON313_ROOT}/python313.dll"
    #   dlltool -d python313.def -l libpython313.a -D python313.dll

    add_library(heap_lens_cpython_fixture STATIC
        fixtures/cpython/src/cpython_object_model.cpp
        fixtures/cpython/src/cpython_runtime.cpp
    )
    target_include_directories(heap_lens_cpython_fixture PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/cpython/include
        ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/toy/include
    )
    # Python's include/lib are PUBLIC: cpython_object_model.hpp is a public
    # header that includes <Python.h>, and the CPython test TU calls the
    # Python C API directly, so both must propagate to consumers of this
    # fixture. (The installed/exported engine target is entirely separate and
    # never depends on Python.)
    target_include_directories(heap_lens_cpython_fixture PUBLIC ${_hl_py_include})
    target_link_libraries(heap_lens_cpython_fixture PUBLIC heap_lens_engine ${_hl_py_lib})
    target_compile_definitions(heap_lens_cpython_fixture PUBLIC
        HEAP_LENS_CPYTHON_FIXTURE_SCRIPT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/cpython/fixture_scripts"
    )
endif()

# --- Foreign-process fixture: a standalone target executable holding a
# known toy object graph, plus a LiveProcessTransport (OpenProcess +
# ReadProcessMemory) and matching ObjectModel that reads it from a
# *different* process. Windows only -- the transport is built on Win32
# process-memory APIs. A raw-offset, foreign-process CPython ObjectModel
# (reading a genuinely separate process's memory the way the original
# scanner did, pinned to one CPython minor since layout isn't stable across
# 3.x minors) remains separate, not-yet-built future work.
if (HEAP_LENS_BUILD_FOREIGN_PROCESS_FIXTURE AND WIN32)
    add_library(heap_lens_foreign_fixture STATIC
        fixtures/foreign/src/foreign_toy_object_model.cpp
        fixtures/foreign/src/go_dynamic_object_model.cpp
    )
    target_include_directories(heap_lens_foreign_fixture PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/foreign/include
        ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/toy/include
    )
    target_link_libraries(heap_lens_foreign_fixture PUBLIC heap_lens_engine)

    add_executable(heap_lens_foreign_toy_target
        fixtures/foreign/target/toy_target.cpp
    )
    target_include_directories(heap_lens_foreign_toy_target PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/toy/include
    )

    # --- Optional Go target: proves the same reader decodes a graph built
    # by a different language/runtime, not just a different process.
    if (HEAP_LENS_BUILD_FOREIGN_PROCESS_GO_FIXTURE)
        find_program(HEAP_LENS_GO_EXECUTABLE go
            HINTS "$ENV{ProgramFiles}/Go/bin" "C:/Program Files/Go/bin")
        if (NOT HEAP_LENS_GO_EXECUTABLE)
            message(WARNING "HEAP_LENS_BUILD_FOREIGN_PROCESS_GO_FIXTURE=ON but no Go toolchain found "
                             "(checked PATH and \"C:/Program Files/Go/bin\"); disabling.")
            set(HEAP_LENS_BUILD_FOREIGN_PROCESS_GO_FIXTURE OFF)
        endif()
    endif()

    if (HEAP_LENS_BUILD_FOREIGN_PROCESS_GO_FIXTURE)
        set(_hl_go_target_dir ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/foreign/target_go)
        set(_hl_go_target_exe ${CMAKE_CURRENT_BINARY_DIR}/heap_lens_foreign_toy_target_go.exe)
        add_custom_command(
            OUTPUT ${_hl_go_target_exe}
            COMMAND ${HEAP_LENS_GO_EXECUTABLE} build -o ${_hl_go_target_exe} .
            WORKING_DIRECTORY ${_hl_go_target_dir}
            DEPENDS ${_hl_go_target_dir}/main.go ${_hl_go_target_dir}/go.mod
            COMMENT "Building Go foreign-process toy target"
        )
        add_custom_target(heap_lens_foreign_toy_target_go ALL DEPENDS ${_hl_go_target_exe})

        # --- The "no contract" dynamic-discovery target: same Go
        # toolchain, a different target program whose fields are all
        # interface{}-typed so GoDynamicObjectModel can discover shape via
        # real Go runtime type metadata instead of a hand-rolled layout.
        set(_hl_go_dynamic_target_dir ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/foreign/target_go_dynamic)
        set(_hl_go_dynamic_target_exe ${CMAKE_CURRENT_BINARY_DIR}/heap_lens_foreign_toy_target_go_dynamic.exe)
        add_custom_command(
            OUTPUT ${_hl_go_dynamic_target_exe}
            COMMAND ${HEAP_LENS_GO_EXECUTABLE} build -o ${_hl_go_dynamic_target_exe} .
            WORKING_DIRECTORY ${_hl_go_dynamic_target_dir}
            DEPENDS ${_hl_go_dynamic_target_dir}/main.go ${_hl_go_dynamic_target_dir}/go.mod
            COMMENT "Building Go foreign-process dynamic-discovery toy target"
        )
        add_custom_target(heap_lens_foreign_toy_target_go_dynamic ALL DEPENDS ${_hl_go_dynamic_target_exe})

        # --- The "blind" target: authored by an isolated agent with no
        # visibility into GoDynamicObjectModel's implementation or the other
        # Go targets' shapes -- only the wire protocol. Proves the reader
        # needs zero code changes to decode a struct graph it has never seen.
        set(_hl_go_blind_target_dir ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/foreign/target_go_blind)
        set(_hl_go_blind_target_exe ${CMAKE_CURRENT_BINARY_DIR}/heap_lens_foreign_toy_target_go_blind.exe)
        add_custom_command(
            OUTPUT ${_hl_go_blind_target_exe}
            COMMAND ${HEAP_LENS_GO_EXECUTABLE} build -o ${_hl_go_blind_target_exe} .
            WORKING_DIRECTORY ${_hl_go_blind_target_dir}
            DEPENDS ${_hl_go_blind_target_dir}/main.go ${_hl_go_blind_target_dir}/go.mod
            COMMENT "Building Go foreign-process blind-authored toy target"
        )
        add_custom_target(heap_lens_foreign_toy_target_go_blind ALL DEPENDS ${_hl_go_blind_target_exe})
    endif()
endif()

# --- Tests ------------------------------------------------------------------
if (HEAP_LENS_BUILD_TESTS)
    add_executable(heap_lens_tests
        tests/test_main.cpp
    )
    target_link_libraries(heap_lens_tests PRIVATE heap_lens_engine heap_lens_toy_fixture)
    target_include_directories(heap_lens_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME heap_lens_tests COMMAND heap_lens_tests)

    # CachingTransport is header-only, core-adjacent infrastructure (see
    # engine/include/heap_lens/caching_transport.hpp) built as part of
    # heap_lens::engine with no extra option -- only its test binary is
    # gated, and only on HEAP_LENS_BUILD_TESTS for the toy-fixture coverage
    # (page-boundary/eviction). The separate live-mutation generation-
    # invalidation coverage against the Go dynamic foreign-process fixture
    # is wired further below, alongside the other Go-fixture tests, since it
    # additionally needs HEAP_LENS_BUILD_FOREIGN_PROCESS_GO_FIXTURE.
    add_executable(heap_lens_caching_transport_tests
        tests/test_caching_transport_main.cpp
    )
    target_link_libraries(heap_lens_caching_transport_tests PRIVATE heap_lens_engine heap_lens_toy_fixture)
    target_include_directories(heap_lens_caching_transport_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME heap_lens_caching_transport_tests COMMAND heap_lens_caching_transport_tests)

    if (HEAP_LENS_BUILD_CPYTHON_FIXTURE)
        add_executable(heap_lens_cpython_tests
            tests/test_cpython_main.cpp
        )
        target_link_libraries(heap_lens_cpython_tests PRIVATE heap_lens_engine heap_lens_cpython_fixture)
        target_include_directories(heap_lens_cpython_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        add_test(NAME heap_lens_cpython_tests COMMAND heap_lens_cpython_tests)

        add_custom_command(TARGET heap_lens_cpython_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${_hl_py_dll_dir}/python313.dll" "$<TARGET_FILE_DIR:heap_lens_cpython_tests>"
            COMMENT "Staging python313.dll next to heap_lens_cpython_tests for the loader"
        )
    endif()

    if (HEAP_LENS_BUILD_FOREIGN_PROCESS_FIXTURE AND WIN32)
        add_executable(heap_lens_foreign_process_tests
            tests/test_foreign_process_main.cpp
        )
        target_link_libraries(heap_lens_foreign_process_tests PRIVATE
            heap_lens_engine heap_lens_foreign_fixture)
        target_include_directories(heap_lens_foreign_process_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        target_compile_definitions(heap_lens_foreign_process_tests PRIVATE
            HEAP_LENS_FOREIGN_TOY_TARGET_PATH="$<TARGET_FILE:heap_lens_foreign_toy_target>")
        add_dependencies(heap_lens_foreign_process_tests heap_lens_foreign_toy_target)
        add_test(NAME heap_lens_foreign_process_tests COMMAND heap_lens_foreign_process_tests)

        if (HEAP_LENS_BUILD_FOREIGN_PROCESS_GO_FIXTURE)
            add_executable(heap_lens_foreign_process_go_tests
                tests/test_foreign_process_go_main.cpp
            )
            target_link_libraries(heap_lens_foreign_process_go_tests PRIVATE
                heap_lens_engine heap_lens_foreign_fixture)
            target_include_directories(heap_lens_foreign_process_go_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
            target_compile_definitions(heap_lens_foreign_process_go_tests PRIVATE
                HEAP_LENS_FOREIGN_TOY_TARGET_GO_PATH="${_hl_go_target_exe}")
            add_dependencies(heap_lens_foreign_process_go_tests heap_lens_foreign_toy_target_go)
            add_test(NAME heap_lens_foreign_process_go_tests COMMAND heap_lens_foreign_process_go_tests)

            add_executable(heap_lens_foreign_process_go_dynamic_tests
                tests/test_foreign_process_go_dynamic_main.cpp
            )
            target_link_libraries(heap_lens_foreign_process_go_dynamic_tests PRIVATE
                heap_lens_engine heap_lens_foreign_fixture)
            target_include_directories(heap_lens_foreign_process_go_dynamic_tests PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/tests)
            target_compile_definitions(heap_lens_foreign_process_go_dynamic_tests PRIVATE
                HEAP_LENS_FOREIGN_TOY_TARGET_GO_DYNAMIC_PATH="${_hl_go_dynamic_target_exe}")
            add_dependencies(heap_lens_foreign_process_go_dynamic_tests heap_lens_foreign_toy_target_go_dynamic)
            add_test(NAME heap_lens_foreign_process_go_dynamic_tests COMMAND heap_lens_foreign_process_go_dynamic_tests)

            # CachingTransport's live-mutation generation-invalidation
            # proof (see engine/include/heap_lens/caching_transport.hpp):
            # needs a genuinely foreign, genuinely live process (an
            # in-process fixture can't have its memory change behind the
            # reader's back the same way), so it's gated the same way as
            # the other Go-dynamic-fixture tests above.
            add_executable(heap_lens_caching_transport_go_dynamic_tests
                tests/test_caching_transport_go_dynamic_main.cpp
            )
            target_link_libraries(heap_lens_caching_transport_go_dynamic_tests PRIVATE
                heap_lens_engine heap_lens_foreign_fixture)
            target_include_directories(heap_lens_caching_transport_go_dynamic_tests PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/tests)
            target_compile_definitions(heap_lens_caching_transport_go_dynamic_tests PRIVATE
                HEAP_LENS_FOREIGN_TOY_TARGET_GO_DYNAMIC_PATH="${_hl_go_dynamic_target_exe}")
            add_dependencies(heap_lens_caching_transport_go_dynamic_tests heap_lens_foreign_toy_target_go_dynamic)
            add_test(NAME heap_lens_caching_transport_go_dynamic_tests COMMAND heap_lens_caching_transport_go_dynamic_tests)

            add_executable(heap_lens_foreign_process_go_blind_tests
                tests/test_foreign_process_go_blind_main.cpp
            )
            target_link_libraries(heap_lens_foreign_process_go_blind_tests PRIVATE
                heap_lens_engine heap_lens_foreign_fixture)
            target_include_directories(heap_lens_foreign_process_go_blind_tests PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/tests)
            target_compile_definitions(heap_lens_foreign_process_go_blind_tests PRIVATE
                HEAP_LENS_FOREIGN_TOY_TARGET_GO_BLIND_PATH="${_hl_go_blind_target_exe}")
            add_dependencies(heap_lens_foreign_process_go_blind_tests heap_lens_foreign_toy_target_go_blind)
            add_test(NAME heap_lens_foreign_process_go_blind_tests COMMAND heap_lens_foreign_process_go_blind_tests)
        endif()
    endif()
endif()

# --- Install / export: make the engine consumable via find_package ---------
# Only the engine (headers, fully header-only) is part of the public library.
# An INTERFACE library produces no binary, so only INCLUDES DESTINATION
# applies here (ARCHIVE/LIBRARY/RUNTIME are for compiled outputs).
install(TARGETS heap_lens_engine
    EXPORT heap_lens-targets
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

install(DIRECTORY engine/include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

# The exported target set, namespaced so downstreams link heap_lens::engine.
install(EXPORT heap_lens-targets
    FILE heap_lens-targets.cmake
    NAMESPACE heap_lens::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/heap_lens
)

set(_hl_cmake_install_dir ${CMAKE_INSTALL_LIBDIR}/cmake/heap_lens)

configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/heap_lens-config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/heap_lens-config.cmake
    INSTALL_DESTINATION ${_hl_cmake_install_dir}
)

write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/heap_lens-config-version.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/heap_lens-config.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/heap_lens-config-version.cmake
    DESTINATION ${_hl_cmake_install_dir}
)
