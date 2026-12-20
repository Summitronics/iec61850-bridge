#!/bin/sh
# Regenerates demo/substation.cfg from demo/substation.scd with libIEC61850's genconfig.
# Needs Java 8 or later. Run it after every change to the SCD and commit both files.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
jar="$here/../third_party/libiec61850/tools/model_generator/genconfig.jar"
java -jar "$jar" "$here/substation.scd" "$here/substation.cfg" -ied Demo -ap AP1
