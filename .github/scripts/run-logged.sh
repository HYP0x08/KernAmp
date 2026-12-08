#!/usr/bin/env bash
# Run a command in a CI step and keep its output. When it fails, the lines that look like errors (and the
# end of the output) also go into one error annotation, so the reason shows on the run's summary page and
# in the check-run API without opening the whole log.
#
#   bash .github/scripts/run-logged.sh "<title>" <command> [args...]
set -uo pipefail

title="$1"
shift
log="$(mktemp)"
"$@" 2>&1 | tee "$log"
rc=${PIPESTATUS[0]}
if [ "$rc" -ne 0 ]; then
  msg="$(grep -E -i '(error|fail|assert|exception|undefined)' "$log" | grep -v -E -i 'warning|-Werror|error_?handler' | head -n 40)"
  msg="${msg}"$'\n''--- last lines ---'$'\n'"$(tail -n 25 "$log")"
  msg="${msg//'%'/'%25'}"
  msg="${msg//$'\r'/}"
  msg="${msg//$'\n'/'%0A'}"
  echo "::error title=${title} (exit ${rc})::${msg}"
fi
rm -f "$log"
exit "$rc"
