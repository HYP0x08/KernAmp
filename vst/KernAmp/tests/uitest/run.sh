#!/bin/bash
# Launch the standalone app with the UI test driver (see README.md), screenshot the window on each
# "snap" step (macOS: needs Screen Recording for the terminal), stop when the script has run.
# run.sh <app-binary> <script> <input.wav>
APP=$1; SCRIPT=$(cd "$(dirname "$2")" && pwd)/$(basename "$2"); INPUT=$3; D=$(dirname "$SCRIPT")
pkill -x KernAmp; sleep 1
rm -f $D/snap $D/progress $D/[0-9][0-9]_*.txt $D/shots_*.png
KERNAMP_UITEST=$SCRIPT KERNAMP_TESTINPUT=$INPUT "$APP" > $D/app.log 2>&1 &
TOTAL=$(grep -cv '^#' $SCRIPT)
for i in $(seq 1 1800); do
  if [ -f $D/snap ]; then
    n=$(cat $D/snap); rm -f $D/snap
    WID=$(swift -e 'import CoreGraphics; let l = CGWindowListCopyWindowInfo([.optionOnScreenOnly], kCGNullWindowID) as! [[String:Any]]; for w in l { if let o = w["kCGWindowOwnerName"] as? String, o == "KernAmp" { print(w["kCGWindowNumber"]!); break } }' 2>/dev/null)
    screencapture -x -o -l$WID $D/shots_$n.png
  fi
  p=$(cut -d' ' -f1 $D/progress 2>/dev/null)
  [ "$p" = "$TOTAL" ] && break
  pgrep -x KernAmp >/dev/null || { echo "APP EXITED"; break; }
  sleep 0.2
done
sleep 0.5; pkill -x KernAmp; echo "progress: $(cat $D/progress 2>/dev/null)"
