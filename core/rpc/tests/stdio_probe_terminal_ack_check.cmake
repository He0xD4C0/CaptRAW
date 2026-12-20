# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 CaptRAW Contributors
if(NOT DEFINED PROBE OR NOT DEFINED INPUT)
  message(FATAL_ERROR "stdio_probe_terminal_ack_check requires -DPROBE=... -DINPUT=...")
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
  "\"id\":\"probe-ack-1\""
  "\"id\":\"probe-intent-2\""
  "\"id\":\"probe-ack-2\""
  "\"event\":\"render.terminal\""
  "\"leaseId\":\"lease-1\""
  "\"leaseId\":\"lease-2\""
  "\"generation\":1"
  "\"generation\":2"
  "\"acknowledged\":true"
)
  string(FIND "${out}" "${fragment}" position)
  if(position EQUAL -1)
    message(FATAL_ERROR "missing fragment ${fragment}; output=${out}")
  endif()
endforeach()
string(REGEX MATCHALL "\"acknowledged\":true" acks "${out}")
list(LENGTH acks ack_count)
if(NOT ack_count EQUAL 2)
  message(FATAL_ERROR "expected two acknowledged:true responses; output=${out}")
endif()
string(FIND "${out}" "acknowledged\":false" refused)
if(NOT refused EQUAL -1)
  message(FATAL_ERROR "unexpected refused ack; output=${out}")
endif()
string(FIND "${out}" "\r" carriage_return)
if(NOT carriage_return EQUAL -1)
  message(FATAL_ERROR "probe output contains CR: ${out}")
endif()
string(REGEX MATCHALL "\n" newlines "${out}")
list(LENGTH newlines newline_count)
if(NOT newline_count EQUAL 6)
  message(FATAL_ERROR "expected 6 LF-terminated lines; output=${out}")
endif()
