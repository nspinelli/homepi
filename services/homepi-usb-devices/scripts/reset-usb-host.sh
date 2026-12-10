#!/usr/bin/env bash
# Resets one xHCI host controller after the kernel has declared it dead.
# Refuses to run for a normal unplug. Exit 3 means "not a dead controller".
set -euo pipefail

host="${1:-}"
if [[ ! "${host}" =~ ^xhci-hcd\.[0-9]+$ ]]; then
  echo "refusing host name: ${host}" >&2
  exit 2
fi

if [[ ! -e "/sys/bus/platform/drivers/xhci-hcd/${host}" ]]; then
  echo "${host} is not bound" >&2
  exit 3
fi

now_sec="$(awk '{print int($1)}' /proc/uptime)"
recent=0
while read -r line; do
  seconds="$(sed -n 's/^\[\s*\([0-9]*\).*/\1/p' <<<"${line}")"
  if [[ -z "${seconds}" ]]; then
    continue
  fi
  if (( now_sec - seconds <= 20 )) && [[ "${line}" == *"HC died"* || "${line}" == *"host controller not responding"* || "${line}" == *"Not enough bandwidth for altsetting"* ]]; then
    recent=1
    break
  fi
done < <(dmesg)

if [[ "${recent}" -ne 1 ]]; then
  echo "${host} has no recent controller failure" >&2
  exit 3
fi

echo "${host}" > /sys/bus/platform/drivers/xhci-hcd/unbind
sleep 1
echo "${host}" > /sys/bus/platform/drivers/xhci-hcd/bind
echo "reset ${host}"
