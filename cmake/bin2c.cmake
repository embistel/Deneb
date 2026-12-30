# A file as a C array: what CUDA's bin2c writes to its standard output, into OUT.
#   cmake -DBIN2C=<bin2c> -DNAME=<array> -DIN=<file> -DOUT=<header> -P bin2c.cmake
execute_process(COMMAND "${BIN2C}" --const --type longlong --name "${NAME}" "${IN}" OUTPUT_FILE "${OUT}" RESULT_VARIABLE failed)
if(failed)
    file(REMOVE "${OUT}")
    message(FATAL_ERROR "bin2c failed on ${IN}: ${failed}")
endif()
