#!/bin/sh
# Installs the package in /packages on a clean system (a container), starts both programs and removes it again.
set -eu
# The mirrors of the systems fail now and then, and while they are renewed a list names packages that are gone: the lists
# are fetched anew and it is tried again. What is wrong with our package fails each time.
insist() {
  for wait in 20 60 120 0; do
    if "$@" >/tmp/log 2>&1; then return 0; fi
    if [ "$wait" -gt 0 ]; then echo "Not installed, once more in $wait s"; sleep "$wait"; $renew >/dev/null 2>&1 || true; fi
  done
  tail -40 /tmp/log
  return 1
}
if command -v apt-get >/dev/null; then
  renew="apt-get update -q"
  $renew >/dev/null 2>&1 || true
  insist apt-get install -y -q --no-install-recommends /packages/*.deb
  take_away="apt-get remove -y -q ctrleda"
elif command -v dnf >/dev/null; then
  renew="dnf makecache -q --refresh"
  insist dnf install -y -q /packages/*.rpm
  take_away="dnf remove -y -q ctrleda"
else
  renew="zypper --non-interactive refresh --force"
  insist zypper --non-interactive install --allow-unsigned-rpm /packages/*.rpm
  take_away="zypper --non-interactive remove ctrleda"
fi
cd /tmp
QT_QPA_PLATFORM=offscreen CTRLEDA_LIBRARIES=none timeout 120 ctrlEDA --screenshot /tmp/check.png
test -s /tmp/check.png
# The plugin for a screen finds its libraries as well, though there is no screen here.
if ldd /opt/ctrleda/plugins/platforms/libqxcb.so | grep "not found"; then echo "The window could not open on X11"; exit 1; fi
echo '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"symbol_list","arguments":{"filter":"ams1117","limit":1}}}' |
  ctrleda-cli mcp | grep -qi ams1117
$take_away >/dev/null 2>&1
if [ -e /opt/ctrleda ] || [ -e /usr/bin/ctrlEDA ]; then echo "Something was left behind"; exit 1; fi
echo "installed, started and removed"
