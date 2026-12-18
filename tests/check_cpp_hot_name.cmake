# hot_add_scripts stops for a script that ends with ".cpp.hot" (doc/plan-single-aot-mode.md, step 2).
# The test passes when the error text appears.
include(${ROOT}/cmake/HotScripts.cmake)
hot_add_scripts(TARGET cpp_hot_name AOT SCRIPTS ${ROOT}/tests/scripts/x.cpp.hot)
