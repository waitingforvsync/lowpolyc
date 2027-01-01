# Write a file's bytes as C, as the elements of an array's initialiser, for a source file to include:
#
#   cmake -DINPUT=<file> -DOUTPUT=<file> -P embed.cmake
#
# C17 has no #embed, and a CMake script needs no tool built for the host first.

file(READ ${INPUT} bytes HEX)

# 32 bytes a line, then each pair of digits as a number
string(REPEAT "[0-9a-f]" 64 line)
string(REGEX REPLACE "(${line})" "\\1\n" bytes "${bytes}")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${bytes}")
file(WRITE ${OUTPUT} "${bytes}\n")
