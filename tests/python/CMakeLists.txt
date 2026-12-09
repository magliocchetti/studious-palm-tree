# Python tooling tests (stdlib-only tools under tools/ingest_dump, tools/ingest_ref_docs, security/)
# run with pytest from the project venv in isolated mode (-I: no user site, no PYTHON* env vars).
# -p no:cacheprovider keeps .pytest_cache out of the source tree.
if(EXISTS "${VI_PYTHON}")
  add_test(NAME python_tools
           COMMAND ${VI_PYTHON} -I -m pytest -q -p no:cacheprovider ${CMAKE_SOURCE_DIR}/tests/python
           WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
  set_tests_properties(python_tools PROPERTIES LABELS "python" TIMEOUT 900)
else()
  message(STATUS "VI: ${VI_PYTHON} not found; python_tools test not registered")
endif()
