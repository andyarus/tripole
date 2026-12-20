#!/usr/bin/env bash
# Disposable Jenkins core, isolated on a GitHub-hosted Ubuntu runner.
set -euo pipefail
cd "$(dirname "$0")/../.."
[[ $(id -u) != 0 ]] || { echo 'Run as a non-root runner user' >&2; exit 1; }
root="$PWD"
tmp=$(mktemp -d)
out="$root/results/jenkins"
container=
cleanup() {
  if [[ -n $container ]]; then docker rm -v "$container" >/dev/null || true; fi
  rm -rf -- "$tmp"
}
trap cleanup EXIT
mkdir -p "$tmp/home/init.groovy.d" "$tmp/input" "$out"
rm -f "$out/summary.json"
revision=$(git rev-parse --verify HEAD)
git archive "$revision" -- CMakeLists.txt src include scripts tests vectors \
    firmware/app firmware/tests/wire_test.c | tar -xC "$tmp/input"
cp ci/jenkins/t13.groovy "$tmp/home/init.groovy.d/t13.groovy"
cp ci/jenkins/build.sh "$tmp/build.sh"
cd "$tmp"
fetch() {
  curl -fLsS --proto '=https' --proto-redir '=https' --retry 2 --retry-delay 1 \
       --max-time 60 --connect-timeout 10 "$1" -o "$2"
}
war_from_mirror() {
  local url=https://get.jenkins.io/war-stable/latest/jenkins.war
  local checksum
  fetch "$url.sha256" checksum || return 1
  checksum=$(awk 'NR == 1 {print $1}' checksum)
  [[ $checksum =~ ^[0-9A-Fa-f]{64}$ ]] || return 1
  fetch "$url" jenkins.war || return 1
  printf '%s  jenkins.war\n' "$checksum" | sha256sum -c -
}
if ! war_from_mirror; then
  echo 'Using the WAR from the official Jenkins LTS image'
  image=jenkins/jenkins:lts-jdk21
  docker pull "$image"
  container=$(docker create --network none "$image")
  rm -f jenkins.war
  docker cp "$container:/usr/share/jenkins/jenkins.war" jenkins.war
fi
sha256sum jenkins.war
java="${JAVA_HOME_21_X64:-${JAVA_HOME:-/usr}}/bin/java"
"$java" -version
# Root only creates the isolated network and brings loopback up. No Docker
# group, runner environment, checkout credentials or elevated rights for Java.
if ! sudo -n unshare --net -- /bin/bash -ec '
  /usr/sbin/ip link set lo up
  uid=$1; gid=$2; shift 2
  exec /usr/bin/setpriv --reuid="$uid" --regid="$gid" --clear-groups --no-new-privs -- "$@"
' runner "$(id -u)" "$(id -g)" /usr/bin/env -i \
    HOME="$tmp" LANG=C.UTF-8 PATH=/usr/local/bin:/usr/bin:/bin JENKINS_HOME="$tmp/home" \
    T13_DIR="$tmp" /usr/bin/timeout -k 10s 12m "$java" -Xmx768m \
    -Duser.home="$tmp" -Djava.awt.headless=true -Djenkins.install.runSetupWizard=false \
    -Dhudson.model.UpdateCenter.never=true -Djenkins.model.Jenkins.slaveAgentPort=-1 \
    -jar "$tmp/jenkins.war" --httpListenAddress=127.0.0.1 --httpPort=0 \
    > "$tmp/jenkins.log" 2>&1; then
  grep -E 'SEVERE|Exception|ERROR|T13|Caused by' jenkins.log | tail -40 || true
  for log in home/jobs/T13/builds/[1-4]/log; do
    if [[ -f "$log" ]]; then tail -30 "$log"; fi
  done
  exit 1
fi
python3 "$root/ci/jenkins/verify.py" "$tmp" "$out" "$revision"
