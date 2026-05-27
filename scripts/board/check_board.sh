#!/bin/sh

set -eu

echo "== system =="
uname -a

echo "== memory =="
free -h

echo "== storage =="
df -h

echo "== network =="
ip addr

echo "== camera devices =="
ls /dev/video* 2>/dev/null || echo "no video device found"
