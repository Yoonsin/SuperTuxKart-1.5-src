#!/usr/bin/env bash
set -e
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../android"
export BUILD_TYPE="${1:?Release or Debug is required}"
exec ./make.sh
