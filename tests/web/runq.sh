#!/bin/sh
# Run one host test binary for `make web-tests`: show only its summary while it
# passes, but never let a failing test stay green. `./t_x | tail -n 1` used to
# eat the exit status, so a broken CSS cascade test still made must return 0.
#   runq.sh <logfile> <tail-lines> -- <command...>
log=$1
n=$2
shift 2
[ "$1" = "--" ] && shift
"$@" > "$log" 2>&1
rc=$?
if [ $rc -eq 0 ]; then
    tail -n "$n" "$log"
else
    echo "--- $* failed (exit $rc); full output: $log"
    tail -n 60 "$log"
fi
exit $rc
