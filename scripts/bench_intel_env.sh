#!/bin/bash
# Run a command inside the dev box with the host Intel iHD VAAPI driver (+ its libigdgmm).
L=${TMPDIR:-/tmp}/kk-intlib; mkdir -p $L
ln -sf /run/host/usr/lib64/libigdgmm.so.12 $L/
export LD_LIBRARY_PATH=$L${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
export LIBVA_DRIVERS_PATH=/run/host/usr/lib64/dri LIBVA_DRIVER_NAME=iHD
exec "$@"
