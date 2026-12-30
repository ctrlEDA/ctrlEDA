#!/bin/sh
# Installs the package in /packages on a clean system (a container), starts both programs and removes it again.
set -eu
if command -v apt-get >/dev/null; then
  apt-get update -q >/dev/null
  apt-get install -y -q --no-install-recommends /packages/*.deb >/tmp/log 2>&1 || { tail -40 /tmp/log; exit 1; }
  take_away="apt-get remove -y -q ctrleda"
elif command -v dnf >/dev/null; then
  dnf install -y -q /packages/*.rpm >/tmp/log 2>&1 || { tail -40 /tmp/log; exit 1; }
  take_away="dnf remove -y -q ctrleda"
else
  zypper --non-interactive install --allow-unsigned-rpm /packages/*.rpm >/tmp/log 2>&1 || { tail -40 /tmp/log; exit 1; }
  take_away="zypper --non-interactive remove ctrleda"
fi
cd /tmp
QT_QPA_PLATFORM=offscreen CTRLEDA_LIBRARIES=none timeout 120 ctrlEDA --screenshot /tmp/check.png
test -s /tmp/check.png
# The plugin for a screen finds its libraries as well, though there is no screen here.
if ldd /opt/ctrleda/plugins/platforms/libqxcb.so | grep "not found"; then echo "The window could not open on X11"; exit 1; fi
echo '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"symbol_list","arguments":{"filter":"stm32f407","limit":1}}}' |
  ctrleda-cli mcp | grep -qi stm32f407
$take_away >/dev/null 2>&1
if [ -e /opt/ctrleda ] || [ -e /usr/bin/ctrlEDA ]; then echo "Something was left behind"; exit 1; fi
echo "installed, started and removed"
