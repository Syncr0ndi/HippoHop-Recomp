# Embed a text file as a C string: cmake -DIN=file -DOUT=file.c -DNAME=symbol -P embed_text.cmake
file(READ "${IN}" content)
string(REPLACE "\\" "\\\\" content "${content}")
string(REPLACE "\"" "\\\"" content "${content}")
string(REPLACE "\r" "" content "${content}")
string(REPLACE "\n" "\\n\"\n\"" content "${content}")
get_filename_component(src_name "${IN}" NAME)
file(WRITE "${OUT}" "/* Generated from ${src_name}. Do not edit. */\nconst char ${NAME}[] =\n\"${content}\";\n")
