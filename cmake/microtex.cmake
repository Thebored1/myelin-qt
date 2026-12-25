# MicroTeX (MIT, https://github.com/NanoMichael/MicroTeX, branch `openmath`,
# pinned commit in third_party/microtex/VERSION) renders LaTeX math into a
# QPainter. Built here as a static library from the vendored sources with its
# Qt graphics backend. Glyphs are drawn from the outlines stored in the .clm2
# font data (GLYPH_RENDER_TYPE=1, "path only"): no font file is registered
# with QFontDatabase, nothing is read from disk, and the output is identical
# on every platform (no hinting differences).
#
# The math font is XITS Math 1.302 (SIL OFL 1.1, Times-like, based on STIX),
# compiled into the library as the Qt resource :/microtex/XITSMath-Regular.clm2.
#
# Requires: find_package(Qt6 ... COMPONENTS Core Gui) before include().
# Defines:  myelin-microtex (STATIC). Consumers include "microtex.h" and
#           "graphic_qt.h"; only src/latexrender.cpp should do so.

set(MYELIN_MICROTEX_DIR ${CMAKE_CURRENT_LIST_DIR}/../third_party/microtex)
get_filename_component(MYELIN_MICROTEX_DIR ${MYELIN_MICROTEX_DIR} ABSOLUTE)
set(_mtx ${MYELIN_MICROTEX_DIR}/lib)

# Same source list as upstream lib/CMakeLists.txt (minus the C wrapper).
add_library(myelin-microtex STATIC
    ${_mtx}/atom/atom.cpp
    ${_mtx}/atom/atom_basic.cpp
    ${_mtx}/atom/atom_char.cpp
    ${_mtx}/atom/atom_misc.cpp
    ${_mtx}/atom/atom_matrix.cpp
    ${_mtx}/atom/atom_row.cpp
    ${_mtx}/atom/atom_space.cpp
    ${_mtx}/atom/atom_stack.cpp
    ${_mtx}/atom/atom_accent.cpp
    ${_mtx}/atom/atom_scripts.cpp
    ${_mtx}/atom/atom_vrow.cpp
    ${_mtx}/atom/atom_operator.cpp
    ${_mtx}/atom/atom_zstack.cpp
    ${_mtx}/atom/atom_sideset.cpp
    ${_mtx}/atom/atom_font.cpp
    ${_mtx}/atom/atom_delim.cpp
    ${_mtx}/atom/atom_root.cpp
    ${_mtx}/atom/atom_frac.cpp
    ${_mtx}/atom/atom_fence.cpp
    ${_mtx}/atom/atom_box.cpp
    ${_mtx}/atom/atom_text.cpp
    ${_mtx}/atom/colors_def.cpp
    ${_mtx}/box/box.cpp
    ${_mtx}/box/box_factory.cpp
    ${_mtx}/box/box_group.cpp
    ${_mtx}/box/box_single.cpp
    ${_mtx}/core/split.cpp
    ${_mtx}/core/formula.cpp
    ${_mtx}/core/formula_def.cpp
    ${_mtx}/core/glue.cpp
    ${_mtx}/core/localized_num.cpp
    ${_mtx}/core/parser.cpp
    ${_mtx}/core/debug_config.cpp
    ${_mtx}/macro/macro.cpp
    ${_mtx}/macro/macro_def.cpp
    ${_mtx}/macro/macro_misc.cpp
    ${_mtx}/macro/macro_scripts.cpp
    ${_mtx}/macro/macro_accent.cpp
    ${_mtx}/macro/macro_colors.cpp
    ${_mtx}/macro/macro_space.cpp
    ${_mtx}/macro/macro_delims.cpp
    ${_mtx}/macro/macro_frac.cpp
    ${_mtx}/macro/macro_styles.cpp
    ${_mtx}/macro/macro_fonts.cpp
    ${_mtx}/env/env.cpp
    ${_mtx}/env/units.cpp
    ${_mtx}/utils/string_utils.cpp
    ${_mtx}/utils/utf.cpp
    ${_mtx}/utils/utils.cpp
    ${_mtx}/otf/clm.cpp
    ${_mtx}/otf/fontsense.cpp
    ${_mtx}/otf/glyph.cpp
    ${_mtx}/otf/otf.cpp
    ${_mtx}/otf/path.cpp
    ${_mtx}/unimath/font_src.cpp
    ${_mtx}/unimath/math_type.cpp
    ${_mtx}/unimath/uni_char.cpp
    ${_mtx}/unimath/uni_font.cpp
    ${_mtx}/unimath/uni_symbol.cpp
    ${_mtx}/graphic/font_style.cpp
    ${_mtx}/graphic/graphic_basic.cpp
    ${_mtx}/graphic/graphic.cpp
    ${_mtx}/render/render.cpp
    ${_mtx}/render/builder.cpp
    ${_mtx}/microtex.cpp
    # Qt graphics backend
    ${MYELIN_MICROTEX_DIR}/platform/qt/graphic_qt.cpp
)
unset(_mtx)

# SYSTEM: warnings from vendored headers are not reported in consumers either.
target_include_directories(myelin-microtex SYSTEM PUBLIC
    ${MYELIN_MICROTEX_DIR}/lib
    ${MYELIN_MICROTEX_DIR}/config
    ${MYELIN_MICROTEX_DIR}/platform/qt
)
target_compile_features(myelin-microtex PUBLIC cxx_std_17)
# 1 = draw glyphs from the outlines in the .clm2 data only.
target_compile_definitions(myelin-microtex PRIVATE GLYPH_RENDER_TYPE=1)
set_target_properties(myelin-microtex PROPERTIES
    AUTOMOC OFF AUTOUIC OFF AUTORCC OFF
    POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(myelin-microtex PRIVATE /W0 /utf-8 /EHsc)
    target_compile_definitions(myelin-microtex PUBLIC _HAS_STD_BYTE=1)
else()
    target_compile_options(myelin-microtex PRIVATE -w -fexceptions)
endif()
target_link_libraries(myelin-microtex PUBLIC Qt6::Core Qt6::Gui)

# Font data as a Qt resource inside the static library. Qt propagates the
# resource object file to whatever links myelin-microtex, so no
# Q_INIT_RESOURCE call is needed. Stored uncompressed: the clm reader then
# parses straight from the mapped resource bytes (no inflate, no copy).
qt_add_resources(myelin-microtex "microtex_fonts"
    PREFIX "/microtex"
    BASE ${MYELIN_MICROTEX_DIR}/res/xits
    OPTIONS -no-compress
    FILES ${MYELIN_MICROTEX_DIR}/res/xits/XITSMath-Regular.clm2
)
