# CMake generated Testfile for 
# Source directory: /home/tejas/Desktop/cutefishOS/cutefish-aistudio
# Build directory: /home/tejas/Desktop/cutefishOS/cutefish-aistudio/build
# 
# This file includes the relevant testing commands required for 
# testing this directory and lists subdirectories to be tested as well.
add_test([=[core_tests]=] "/home/tejas/Desktop/cutefishOS/cutefish-aistudio/build/cutefish-aistudio-tests")
set_tests_properties([=[core_tests]=] PROPERTIES  _BACKTRACE_TRIPLES "/home/tejas/Desktop/cutefishOS/cutefish-aistudio/CMakeLists.txt;153;add_test;/home/tejas/Desktop/cutefishOS/cutefish-aistudio/CMakeLists.txt;0;")
subdirs("toolkit-base")
subdirs("llama.cpp")
subdirs("whisper.cpp")
