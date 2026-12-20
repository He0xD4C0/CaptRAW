# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 CaptRAW Contributors
if(NOT DEFINED PROBE OR NOT DEFINED INPUT)
  message(FATAL_ERROR "stdio_probe_terminal_check requires -DPROBE=... -DINPUT=...")
endif()

execute_process(
  COMMAND "${PROBE}" --session probe-session --simulate-terminal
  INPUT_FILE "${INPUT}"
  OUTPUT_VARIABLE out
  ERROR_VARIABLE err
  RESULT_VARIABLE rc
)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "probe exited with ${rc}; stderr=${err}")
endif()
if(NOT err STREQUAL "")
  message(FATAL_ERROR "probe wrote stderr: ${err}")
endif()

foreach(fragment IN ITEMS
  "\"id\":\"probe-intent-1\""
  "\"id\":\"probe-intent-2\""
  "\"event\":\"render.terminal\""
  "\"sessionId\":\"probe-session\""
  "\"generation\":1"
  "\"generation\":2"
  "\"jobId\":\"core-job-1\""
  "\"jobId\":\"core-job-2\""
  "\"width\":2"
  "\"height\":2"
  "\"encoding\":\"rgba8\""
  "\"colorSpace\":\"srgb\""
  "\"leases\":["
  "\"role\":\"base\""
)
  string(FIND "${out}" "${fragment}" position)
  if(position EQUAL -1)
    message(FATAL_ERROR "missing fragment ${fragment}; output=${out}")
  endif()
endforeach()

string(FIND "${out}" "\r" carriage_return)
if(NOT carriage_return EQUAL -1)
  message(FATAL_ERROR "probe output contains CR: ${out}")
endif()
string(REGEX MATCHALL "\n" newlines "${out}")
list(LENGTH newlines newline_count)
if(NOT newline_count EQUAL 4)
  message(FATAL_ERROR "expected 4 LF-terminated lines; output=${out}")
endif()
