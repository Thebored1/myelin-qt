cmake_minimum_required(VERSION 3.16)

project(MyelinNotes VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Only LGPL-licensed Qt modules are used: Core, Gui and Widgets.
# Do not add GPL-only modules (Qt Charts, Qt Data Visualization,
# Qt Virtual Keyboard, ...).
# QtPdf is available as LGPL-3 (Debian copyright: "LGPL-3 or GPL-2");
# we use it under LGPLv3. No GPL-only Qt module is used.
find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets Pdf PdfWidgets)

# md4c is MIT licensed and linked as an external library.
find_path(MD4C_INCLUDE_DIR NAMES md4c-html.h REQUIRED)
find_library(MD4C_LIBRARY NAMES md4c REQUIRED)
find_library(MD4C_HTML_LIBRARY NAMES md4c-html REQUIRED)

qt_standard_project_setup()

qt_add_executable(myelin-notes
    src/main.cpp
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
)

qt_add_resources(myelin-notes "publish"
    PREFIX "/publish"
    BASE resources
    FILES resources/verify.py resources/reader.js
)

target_include_directories(myelin-notes PRIVATE ${MD4C_INCLUDE_DIR})
target_link_libraries(myelin-notes PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Pdf Qt6::PdfWidgets
    ${MD4C_LIBRARY} ${MD4C_HTML_LIBRARY}
    z
)

include(GNUInstallDirs)
install(TARGETS myelin-notes
    BUNDLE DESTINATION .
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)