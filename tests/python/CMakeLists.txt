# Python tooling tests: the stdlib-only tools under tools/ and security/ (fetch_deps, check_must_run,
# gpu_corpus, hw_probe, the RDNA2 table generator, the campaign, ingest_dump, ingest_ref_docs,
# toolchain_integrity, audit_repo), run with pytest from the project venv in isolated mode
# (-I: no user site, no PYTHON* env vars).
# -p no:cacheprovider keeps .pytest_cache out of the source tree.
if(EXISTS "${VI_PYTHON}")
  add_test(NAME python_tools
           COMMAND ${VI_PYTHON} -I -m pytest -q -p no:cacheprovider ${CMAKE_SOURCE_DIR}/tests/python
           WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
  set_tests_properties(python_tools PROPERTIES LABELS "python" TIMEOUT 900)
else()
  message(STATUS "VI: ${VI_PYTHON} not found; python_tools test not registered")
endif()
