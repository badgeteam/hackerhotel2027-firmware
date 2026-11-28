#!/bin/sh
# The hardware test against a badge on USB: see the comment at the top of
# hw_test.py, or run it with --help. Not part of tools/run_tests.sh or CI.
# PYTHON picks the interpreter (one with pyusb, and pyserial for the banana).
exec "${PYTHON:-python3}" "$(dirname "$0")/hw_test.py" "$@"
