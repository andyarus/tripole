#!/bin/sh
set -eu
# Each run starts from the same exported commit and gets a new CMake tree.
mkdir -p evidence
rm -f evidence/check.log evidence/junit.xml evidence/exit-code
mkdir "work-$BUILD_NUMBER"
cp -R "$T13_DIR/input/." "work-$BUILD_NUMBER/"
cd "work-$BUILD_NUMBER"
case "$BUILD_NUMBER" in
  1|4) ;;
  2) sed -i 's/"spread_us": 2340,/"spread_us": 2341,/' tests/cases.json
     grep -q '"spread_us": 2341,' tests/cases.json ;;
  3) sed -i 's/^if(BUILD_TESTING)$/if(FALSE)/' CMakeLists.txt
     grep -q '^if(FALSE)$' CMakeLists.txt ;;
  *) exit 64 ;;
esac
rc=0
TRP_CI_RUN=local sh scripts/ci.sh release || rc=$?
dir=build-ci-local/release
cp "$dir/check.log" ../evidence/
if [ -f "$dir/junit.xml" ]; then cp "$dir/junit.xml" ../evidence/; fi
echo "$rc" > ../evidence/exit-code
exit "$rc"
