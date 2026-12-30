cmake_minimum_required(VERSION 3.19)

project(MyelinNotes VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Only LGPL-licensed Qt modules are used: Core, Gui, Widgets, Pdf,
# PdfWidgets and Network. Do not add GPL-only modules (Qt Charts,
# Qt Data Visualization, Qt Virtual Keyboard, ...).
# QtPdf is available as LGPL-3 (Debian copyright: "LGPL-3 or GPL-2");
# we use it under LGPLv3. No GPL-only Qt module is used.
find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Widgets Pdf PdfWidgets Network)

# md4c is MIT licensed and linked as an external library.
find_path(MD4C_INCLUDE_DIR NAMES md4c-html.h REQUIRED)
find_library(MD4C_LIBRARY NAMES md4c REQUIRED)
find_library(MD4C_HTML_LIBRARY NAMES md4c-html REQUIRED)

# SQLite (public domain) with FTS5 for search.
find_package(SQLite3 REQUIRED)
# CMake before 4.3 calls the target SQLite::SQLite3.
if(NOT TARGET SQLite3::SQLite3)
    add_library(SQLite3::SQLite3 ALIAS SQLite::SQLite3)
endif()

# Tesseract (Apache-2.0) — native C++ OCR, linked directly. The repository
# carries only its public C++ headers as a build fallback for systems with the
# runtime library but no -dev package; a system dev installation is preferred.
find_path(TESSERACT_INCLUDE_DIR NAMES tesseract/baseapi.h
    HINTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/tesseract/include)
find_library(TESSERACT_LIBRARY NAMES tesseract)
if(NOT TESSERACT_LIBRARY)
    find_file(TESSERACT_LIBRARY NAMES libtesseract.so.5 libtesseract.so.4 libtesseract.dylib
        HINTS /usr/lib/x86_64-linux-gnu /usr/lib/aarch64-linux-gnu /usr/lib64 /usr/lib /usr/local/lib)
endif()
if(NOT TESSERACT_INCLUDE_DIR OR NOT TESSERACT_LIBRARY)
    message(FATAL_ERROR "Tesseract (Apache-2.0) is required: install libtesseract-dev or provide its runtime library")
endif()
find_path(TESSERACT_TESSDATA_DIR NAMES eng.traineddata
    HINTS /usr/share/tesseract-ocr/5/tessdata /usr/share/tesseract-ocr/4.00/tessdata
          /usr/share/tessdata /usr/local/share/tessdata)
if(NOT TESSERACT_TESSDATA_DIR)
    set(TESSERACT_TESSDATA_DIR "")
endif()
message(STATUS "Tesseract: ${TESSERACT_LIBRARY} (headers: ${TESSERACT_INCLUDE_DIR}, tessdata: ${TESSERACT_TESSDATA_DIR})")
# Tesseract's LSTM uses OpenMP internally. Limit OCR to one background core so
# note switching, PDF rendering and typing keep the other cores.
if(UNIX AND NOT APPLE AND NOT ANDROID)
    find_library(GOMP_LIBRARY NAMES gomp)
    if(NOT GOMP_LIBRARY)
        find_file(GOMP_LIBRARY NAMES libgomp.so.1
            HINTS /usr/lib/x86_64-linux-gnu /lib/x86_64-linux-gnu /usr/lib64 /usr/lib)
    endif()
    if(GOMP_LIBRARY)
        set(MYELIN_OCR_SINGLE_THREAD 1)
    endif()
endif()

qt_standard_project_setup()

# MicroTeX (MIT) + XITS Math (OFL): LaTeX formula rendering (src/latexrender.h).
include(cmake/microtex.cmake)

option(MYELIN_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
if(MYELIN_SANITIZE)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined)
        add_compile_definitions(MYELIN_SANITIZE=1)
    else()
        message(WARNING "MYELIN_SANITIZE is only supported with GCC and Clang")
    endif()
endif()

# App code lives in a static library so the performance benchmark links the
# exact same code as the app.
qt_add_library(myelin-core STATIC
    src/mainwindow.h
    src/mainwindow_p.h
    src/mainwindow.cpp
    src/mainwindow_canvas.cpp
    src/mainwindow_editor.cpp
    src/mainwindow_sources.cpp
    src/mainwindow_ui.cpp
    src/mainwindow_worklist.cpp
    src/mainwindow_history.cpp
    src/mainwindow_canvasmenus.cpp
    src/mainwindow_library.cpp
    src/pinchzoom.h
    src/sourcelibrary.h
    src/sourcelibrary.cpp
    src/anchor.h
    src/anchor.cpp
    src/markdowneditor.h
    src/markdowneditor_p.h
    src/markdowneditor.cpp
    src/markdowneditor_edit.cpp
    src/markdowneditor_format.cpp
    src/markdowneditor_render.cpp
    src/markdowneditor_scroll.cpp
    src/markdowneditor_tables.cpp
    src/markdownrenderer.h
    src/markdownrenderer.cpp
    src/note.h
    src/note.cpp
    src/notestore.h
    src/notestore.cpp
    src/documentstore.h
    src/documentstore.cpp
    src/canvasstore.h
    src/canvasstore.cpp
    src/canvasmigrations.h
    src/canvasmigrations.cpp
    src/canvasroute.h
    src/canvasroute.cpp
    src/sourceidentitybinder.h
    src/sourceidentitybinder.cpp
    src/canvasvalidation.h
    src/canvasvalidation.cpp
    src/canvascuration.h
    src/canvascuration.cpp
    src/canvasinspector.h
    src/canvasinspector.cpp
    src/canvaswidget.h
    src/canvaswidget_p.h
    src/canvasvisuals.h
    src/canvasvisuals.cpp
    src/canvaswidget.cpp
    src/canvaswidget_camera.cpp
    src/canvaswidget_edit.cpp
    src/canvaswidget_history.cpp
    src/canvaswidget_curation.cpp
    src/canvaswidget_input.cpp
    src/canvaswidget_paint.cpp
    src/canvaswidget_sources.cpp
    src/inwindow.h
    src/inwindow.cpp
    src/sourceexcursion.h
    src/sourceexcursion.cpp
    src/sourcepane.h
    src/sourcepane_p.h
    src/sourcepane.cpp
    src/sourcepane_find.cpp
    src/sourcepane_helpers.cpp
    src/sourcepane_liquid.cpp
    src/sourcepane_marks.cpp
    src/sourcepane_formulas.cpp
    src/sourcepane_ui.cpp
    src/sourcepane_views.cpp
    src/pdfselectionview.h
    src/pdfselectionview_p.h
    src/pdfselectionview.cpp
    src/pdfselectionview_annotations.cpp
    src/pdfselectionview_geometry.cpp
    src/pdfselectionview_input.cpp
    src/pdfselectionview_paint.cpp
    src/pdfselectionview_selection.cpp
    src/pdfselectionview_history.cpp
    src/sourcemark.h
    src/sourcemark.cpp
    src/modelmanifest.h
    src/modelmanifest.cpp
    src/paragraphsplit.h
    src/paragraphsplit.cpp
    src/paragraphrank.h
    src/paragraphrank.cpp
    src/paragraphindex.h
    src/paragraphindex.cpp
    src/ocr.h
    src/ocr.cpp
    src/ocrlayout.h
    src/ocrlayout.cpp
    src/ocroverlay.cpp
    src/ocrindex.h
    src/ocrindex.cpp
    src/imageview.h
    src/imageview.cpp
    src/sourceblock.h
    src/sourceblock.cpp
    src/sourceblockstore.cpp
    src/sourceblockextract.cpp
    src/sourceblocktext.cpp
    src/sourceblockindex.cpp
    src/pdfiumlib.h
    src/pdfiumlib.cpp
    src/onnxlib.h
    src/onnxlib.cpp
    src/formulaengine.h
    src/formulaengine.cpp
    src/formulamatch.cpp
    src/latexrender.h
    src/latexrender.cpp
    src/pdftextpage.h
    src/pdftextpage.cpp
    src/formulaplace.h
    src/formulaplace.cpp
    src/formulastore.h
    src/formulastore.cpp
    src/formulaindex.h
    src/formulaindex.cpp
    src/formulareview.h
    src/formulareview.cpp
    src/liquidview.h
    src/liquidview_p.h
    src/liquidview.cpp
    src/liquidview_crops.cpp
    src/liquidview_input.cpp
    src/liquidview_layout.cpp
    src/liquidview_paint.cpp
    src/liquidview_formulas.cpp
    src/liquidview_typeset.cpp
    src/liquidview_selection.cpp
    src/theme.h
    src/theme.cpp
    src/toolbar.h
    src/toolbar.cpp
    src/historystore.h
    src/historystore.cpp
    src/historydialog.h
    src/historydialog.cpp
    src/activitybar.h
    src/sourcedock.h
    src/sourcedock.cpp
    src/findbar.h
    src/findbar.cpp
    src/homewidgets.h
    src/homewidgets.cpp
    src/windowchrome.h
    src/windowchrome.cpp
    src/activitybar.cpp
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
          resources/canvas_reader.js resources/canvas_reader.html
          resources/harrier-model.json
          resources/formula-models.json
)

# Bundled fonts (SIL Open Font License 1.1): Noto Mono for note text, JetBrains
# Mono for code. Inter, the interface face, is taken from the system.
qt_add_resources(myelin-core "fonts"
    PREFIX "/fonts"
    BASE resources/fonts
    FILES resources/fonts/JetBrainsMono-Regular.ttf resources/fonts/JetBrainsMono-Italic.ttf
          resources/fonts/JetBrainsMono-Bold.ttf resources/fonts/NotoMono-Regular.ttf
          resources/fonts/NotoMono-Bold.ttf
)

target_include_directories(myelin-core PUBLIC src ${MD4C_INCLUDE_DIR} ${TESSERACT_INCLUDE_DIR})

# pdfium (BSD-3/Apache-2.0, prebuilt from bblanchon/pdfium-binaries) for PDF
# geometry QtPdf does not expose. Loaded at runtime (LoadLibrary / dlopen, see
# pdfiumlib.h), never linked: it carries its own FreeType. Only its headers
# are used at build time; the library is copied next to the executables.
set(PDFIUM_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/pdfium)
if(WIN32)
    set(PDFIUM_LIBRARY_NAME "pdfium.dll")
elseif(APPLE)
    set(PDFIUM_LIBRARY_NAME "libpdfium.dylib")
else()
    set(PDFIUM_LIBRARY_NAME "libpdfium.so")
endif()
set(PDFIUM_LIBRARY_SOURCE "${PDFIUM_DIR}/lib/${PDFIUM_LIBRARY_NAME}" CACHE FILEPATH
    "Platform pdfium shared library copied next to the executables")
if(NOT EXISTS "${PDFIUM_LIBRARY_SOURCE}")
    message(FATAL_ERROR
        "pdfium library not found at ${PDFIUM_LIBRARY_SOURCE}. "
        "Provide a platform build for ${PDFIUM_LIBRARY_NAME} via -DPDFIUM_LIBRARY_SOURCE=/path/to/library.")
endif()
target_include_directories(myelin-core PUBLIC ${PDFIUM_DIR}/include)
target_compile_definitions(myelin-core PRIVATE
    MYELIN_PDFIUM_SOURCE_PATH="${PDFIUM_LIBRARY_SOURCE}"
    MYELIN_TESSDATA_DEFAULT="${TESSERACT_TESSDATA_DIR}")
if(MYELIN_OCR_SINGLE_THREAD)
    target_compile_definitions(myelin-core PRIVATE MYELIN_OCR_SINGLE_THREAD=1)
    target_link_libraries(myelin-core PUBLIC ${GOMP_LIBRARY})
endif()
configure_file("${PDFIUM_LIBRARY_SOURCE}" "${CMAKE_CURRENT_BINARY_DIR}/${PDFIUM_LIBRARY_NAME}" COPYONLY)

# ONNX Runtime (MIT, official release, third_party/onnxruntime) for formula
# detection/recognition. Like pdfium it is loaded at runtime (onnxlib.h);
# only the C API header is used at build time. Optional: without the library
# formulas stay crops.
set(ONNXRUNTIME_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime)
if(WIN32)
    set(ONNXRUNTIME_LIBRARY_NAME "onnxruntime.dll")
elseif(APPLE)
    set(ONNXRUNTIME_LIBRARY_NAME "libonnxruntime.dylib")
else()
    set(ONNXRUNTIME_LIBRARY_NAME "libonnxruntime.so")
endif()
set(ONNXRUNTIME_LIBRARY_SOURCE "${ONNXRUNTIME_DIR}/lib/${ONNXRUNTIME_LIBRARY_NAME}" CACHE FILEPATH
    "Platform ONNX Runtime shared library copied next to the executables")
target_include_directories(myelin-core PRIVATE ${ONNXRUNTIME_DIR}/include)
if(EXISTS "${ONNXRUNTIME_LIBRARY_SOURCE}")
    target_compile_definitions(myelin-core PRIVATE
        MYELIN_ONNXRUNTIME_SOURCE_PATH="${ONNXRUNTIME_LIBRARY_SOURCE}")
    configure_file("${ONNXRUNTIME_LIBRARY_SOURCE}"
        "${CMAKE_CURRENT_BINARY_DIR}/${ONNXRUNTIME_LIBRARY_NAME}" COPYONLY)
else()
    message(STATUS "ONNX Runtime library not found at ${ONNXRUNTIME_LIBRARY_SOURCE}: formula recognition disabled unless a system libonnxruntime is present")
endif()

# The formula models ship with the app: the files named and pinned in
# resources/formula-models.json. A build runs from the source tree's copy.
set(FORMULA_MODELS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/resources/formula-models)
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/resources/formula-models.json FORMULA_MANIFEST)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS resources/formula-models.json)
string(JSON FORMULA_MODEL_COUNT LENGTH "${FORMULA_MANIFEST}" files)
math(EXPR FORMULA_MODEL_LAST "${FORMULA_MODEL_COUNT} - 1")
set(FORMULA_MODEL_FILES)
foreach(i RANGE ${FORMULA_MODEL_LAST})
    string(JSON FORMULA_MODEL_NAME GET "${FORMULA_MANIFEST}" files ${i} filename)
    if(NOT EXISTS "${FORMULA_MODELS_DIR}/${FORMULA_MODEL_NAME}")
        message(FATAL_ERROR "Formula model missing: ${FORMULA_MODELS_DIR}/${FORMULA_MODEL_NAME}")
    endif()
    list(APPEND FORMULA_MODEL_FILES "${FORMULA_MODELS_DIR}/${FORMULA_MODEL_NAME}")
endforeach()
target_compile_definitions(myelin-core PRIVATE
    MYELIN_FORMULA_MODELS_SOURCE_PATH="${FORMULA_MODELS_DIR}")
if(APPLE)
    enable_language(OBJCXX)
    target_sources(myelin-core PRIVATE src/windowchrome_mac.mm)
    target_link_libraries(myelin-core PUBLIC "-framework AppKit")
endif()

target_link_libraries(myelin-core PUBLIC
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Pdf Qt6::PdfWidgets Qt6::Network
    ${MD4C_LIBRARY} ${MD4C_HTML_LIBRARY}
    SQLite3::SQLite3
    ${TESSERACT_LIBRARY}
    z
    ${CMAKE_DL_LIBS}
)
target_link_libraries(myelin-core PRIVATE myelin-microtex)

qt_add_executable(myelin-notes src/main.cpp)
target_link_libraries(myelin-notes PRIVATE myelin-core)

# Performance budgets. Performance is the key requirement (see CLAUDE.md):
# `ctest` fails if any hot path gets slower than its budget.
# Optional local evaluation harness for tools/ocr_eval.cpp, run against a
# folder of your own screenshots. Not built by default.
option(MYELIN_BUILD_OCR_EVAL "Build the screenshot OCR evaluation harness" OFF)

option(MYELIN_BUILD_BENCH "Build the performance benchmark" ON)
if(MYELIN_BUILD_BENCH)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    enable_testing()
    qt_add_executable(perf-bench tests/perf_bench.cpp)
    target_link_libraries(perf-bench PRIVATE myelin-core Qt6::Test)
    add_test(NAME performance COMMAND perf-bench)

    qt_add_executable(network-dialog-test tests/network_dialog_test.cpp)
    target_link_libraries(network-dialog-test PRIVATE myelin-core)
    add_test(NAME network-dialog COMMAND network-dialog-test)

    qt_add_executable(format-test tests/format_test.cpp)
    target_link_libraries(format-test PRIVATE myelin-core Qt6::Test)
    add_test(NAME formatting COMMAND format-test)

    qt_add_executable(semantic-test tests/semantic_test.cpp)
    target_link_libraries(semantic-test PRIVATE myelin-core)
    target_compile_definitions(semantic-test PRIVATE
        MYELIN_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME semantic COMMAND semantic-test)

    qt_add_executable(selection-test tests/selection_test.cpp)
    target_link_libraries(selection-test PRIVATE myelin-core Qt6::Test)
    add_test(NAME selection COMMAND selection-test)

    qt_add_executable(regression-test tests/regression_test.cpp)
    target_link_libraries(regression-test PRIVATE myelin-core Qt6::Test)
    target_compile_definitions(regression-test PRIVATE
        MYELIN_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME regression COMMAND regression-test)

    qt_add_executable(fundamentals-test tests/fundamentals_test.cpp)
    target_link_libraries(fundamentals-test PRIVATE myelin-core)
    target_compile_definitions(fundamentals-test PRIVATE
        MYELIN_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME fundamentals COMMAND fundamentals-test)

    qt_add_executable(canvas-contract-test tests/canvas_contract_test.cpp)
    target_link_libraries(canvas-contract-test PRIVATE myelin-core Qt6::Test)
    target_compile_definitions(canvas-contract-test PRIVATE
        MYELIN_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME canvas-contract COMMAND canvas-contract-test)

    qt_add_executable(canvas-style-test tests/canvas_style_test.cpp)
    target_link_libraries(canvas-style-test PRIVATE myelin-core Qt6::Test)
    target_compile_definitions(canvas-style-test PRIVATE
        MYELIN_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME canvas-style COMMAND canvas-style-test)
    set_tests_properties(canvas-style PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)

    qt_add_executable(inwindow-test tests/inwindow_test.cpp)
    target_link_libraries(inwindow-test PRIVATE myelin-core Qt6::Test)
    add_test(NAME inwindow COMMAND inwindow-test)
    set_tests_properties(inwindow PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)

    qt_add_executable(ocr-test tests/ocr_test.cpp)
    target_link_libraries(ocr-test PRIVATE myelin-core Qt6::Test)
    add_test(NAME ocr COMMAND ocr-test)

    qt_add_executable(theme-test tests/theme_test.cpp)
    target_link_libraries(theme-test PRIVATE myelin-core Qt6::Test)
    add_test(NAME theme COMMAND theme-test)

    qt_add_executable(latexrender-test tests/latexrender_test.cpp)
    target_link_libraries(latexrender-test PRIVATE myelin-core Qt6::Test)
    add_test(NAME latexrender COMMAND latexrender-test)

    qt_add_executable(formula-test tests/formula_test.cpp)
    target_link_libraries(formula-test PRIVATE myelin-core Qt6::Test SQLite3::SQLite3)
    target_compile_definitions(formula-test PRIVATE
        MYELIN_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME formula COMMAND formula-test)
    set_tests_properties(formula PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    set_tests_properties(performance network-dialog formatting semantic selection regression fundamentals canvas-contract ocr
        PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    set_tests_properties(performance PROPERTIES TIMEOUT 300)
    set_tests_properties(network-dialog formatting semantic selection regression fundamentals canvas-contract ocr
        PROPERTIES TIMEOUT 120)
endif()

if(MYELIN_BUILD_OCR_EVAL)
    qt_add_executable(ocr-eval tools/ocr_eval.cpp)
    target_link_libraries(ocr-eval PRIVATE myelin-core)
endif()

include(GNUInstallDirs)
install(TARGETS myelin-notes
    BUNDLE DESTINATION .
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(FILES LICENSE LICENSE-EXPORT-EXCEPTION LICENSE-THIRD-PARTY
    DESTINATION ${CMAKE_INSTALL_DATADIR}/myelin-notes
)
# Libraries loaded at runtime go to a private folder (see candidates() in
# pdfiumlib.cpp and onnxlib.cpp), beside the program on Windows.
if(WIN32)
    set(MYELIN_PRIVATE_LIBDIR ${CMAKE_INSTALL_BINDIR})
else()
    set(MYELIN_PRIVATE_LIBDIR lib/myelin-notes)
endif()
install(PROGRAMS "${PDFIUM_LIBRARY_SOURCE}" DESTINATION ${MYELIN_PRIVATE_LIBDIR})
install(FILES ${PDFIUM_DIR}/LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/myelin-notes/pdfium)
install(DIRECTORY ${PDFIUM_DIR}/licenses DESTINATION ${CMAKE_INSTALL_DATADIR}/myelin-notes/pdfium)
if(EXISTS "${ONNXRUNTIME_LIBRARY_SOURCE}")
    install(PROGRAMS "${ONNXRUNTIME_LIBRARY_SOURCE}" DESTINATION ${MYELIN_PRIVATE_LIBDIR})
    install(FILES ${ONNXRUNTIME_DIR}/LICENSE ${ONNXRUNTIME_DIR}/ThirdPartyNotices.txt
        DESTINATION ${CMAKE_INSTALL_DATADIR}/myelin-notes/onnxruntime)
endif()
install(FILES ${FORMULA_MODEL_FILES}
        ${FORMULA_MODELS_DIR}/LICENSE-Apache-2.0 ${FORMULA_MODELS_DIR}/LICENSE-MIT
    DESTINATION ${CMAKE_INSTALL_DATADIR}/myelin-notes/models/formula)



