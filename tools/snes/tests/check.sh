#!/bin/sh
# Reads suite.sh output on stdin and compares video/audio hashes against
# a golden file (default tests/golden.txt; see `make golden`). Exit 1 on
# any mismatch. Usage: tests/check.sh [golden]
set -eu
cd "$(dirname "$0")/.."
awk 'NR==FNR { v[$1]=$2; a[$1]=$3; next }
     { tot++; s="ok";
       if (!($1 in v)) s="NEW";
       else if ($2!=v[$1] && $3!=a[$1]) s="DIFF(video+audio)";
       else if ($2!=v[$1]) s="DIFF(video)";
       else if ($3!=a[$1]) s="DIFF(audio)";
       if (s!="ok") { bad++; print s, $1 } }
     END { printf "%d/%d match the recorded hashes\n", tot-bad, tot; exit bad>0 }' "${1:-tests/golden.txt}" -
