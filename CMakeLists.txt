cmake_minimum_required(VERSION 3.16)

project(MyelinNotes VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Only LGPL-licensed Qt modules are used: Core, Gui and Widgets.
# Do not add GPL-only modules (Qt Charts, Qt Data Visualization,
# Qt Virtual Keyboard, ...).
# QtPdf is available as LGPL-3 (Debian copyright: "LGPL-3 or GPL-2");
# we use it under LGPLv3. No GPL-only Qt module is used.
find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets Pdf PdfWidgets Network)

# md4c is MIT licensed and linked as an external library.
find_path(MD4C_INCLUDE_DIR NAMES md4c-html.h REQUIRED)
find_library(MD4C_LIBRARY NAMES md4c REQUIRED)
find_library(MD4C_HTML_LIBRARY NAMES md4c-html REQUIRED)

# SQLite (public domain) with FTS5 for search.
find_package(SQLite3 REQUIRED)

qt_standard_project_setup()

# App code lives in a static library so the performance benchmark links the
# exact same code as the app.
qt_add_library(myelin-core STATIC
    src/mainwindow.h
    src/mainwindow.cpp
    src/anchor.h
    src/anchor.cpp
    src/markdowneditor.h
    src/markdowneditor.cpp
    src/markdownrenderer.h
    src/markdownrenderer.cpp
    src/note.h
    src/note.cpp
    src/notestore.h
    src/notestore.cpp
    src/sourcepane.h
    src/sourcepane.cpp
    src/pdfselectionview.h
    src/pdfselectionview.cpp
    src/theme.h
    src/theme.cpp
    src/exporter.h
    src/exporter.cpp
    src/paperfetch.h
    src/paperfetch.cpp
    src/searchindex.h
    src/searchindex.cpp
    src/searchpalette.h
    src/searchpalette.cpp
)

qt_add_resources(myelin-core "publish"
    PREFIX "/publish"
    BASE resources
    FILES resources/verify.py resources/reader.js resources/reader.html
)

target_include_directories(myelin-core PUBLIC src ${MD4C_INCLUDE_DIR})
target_link_libraries(myelin-core PUBLIC
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Pdf Qt6::PdfWidgets Qt6::Network
    ${MD4C_LIBRARY} ${MD4C_HTML_LIBRARY}
    SQLite3::SQLite3
    z
)

qt_add_executable(myelin-notes src/main.cpp)
target_link_libraries(myelin-notes PRIVATE myelin-core)

# Performance budgets. Performance is the key requirement (see CLAUDE.md):
# `ctest` fails if any hot path gets slower than its budget.
option(MYELIN_BUILD_BENCH "Build the performance benchmark" ON)
if(MYELIN_BUILD_BENCH)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    enable_testing()
    qt_add_executable(perf-bench tests/perf_bench.cpp)
    target_link_libraries(perf-bench PRIVATE myelin-core Qt6::Test)
    add_test(NAME performance COMMAND perf-bench)
    set_tests_properties(performance PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        TIMEOUT 300)
endif()

include(GNUInstallDirs)
install(TARGETS myelin-notes
    BUNDLE DESTINATION .
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)