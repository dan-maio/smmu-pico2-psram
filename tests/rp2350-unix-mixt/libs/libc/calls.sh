#!/bin/sh
# calls.sh READELF LIB - fail if a short call (BL / B.W, +-16 MB) of the
# library goes to a symbol it does not define: the OS or arm_sup may be
# farther than that. Only sys.c (-mlong-calls) may call out.
set -e
"$1" -sW "$2" | awk '$7 == "UND" && $8 != "" { print $8 }' | sort -u > "$2.und"
"$1" -rW "$2" | awk '$3 ~ /R_ARM_(THM_CALL|THM_JUMP24|CALL|JUMP24|THM_JUMP19)/ { print $5 }' \
  | sort -u > "$2.calls"
bad=$(comm -12 "$2.und" "$2.calls")
rm -f "$2.und" "$2.calls"
if [ -n "$bad" ]; then
  echo "$2: short calls out of the library: $bad" >&2
  exit 1
fi
