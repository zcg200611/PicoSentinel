#!/bin/sh

set -eu

cmake -S app -B app/build-host
cmake --build app/build-host
