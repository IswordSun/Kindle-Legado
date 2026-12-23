#!/bin/sh
set -eu

PATH="$PATH:/sbin:/usr/sbin"
chain=KL_WIFI_UPLOAD

close() {
    if iptables -S "$chain" >/dev/null 2>&1; then
        iptables -F "$chain"
        iptables -D INPUT -i wlan0 -p tcp -j "$chain" 2>/dev/null || :
        iptables -X "$chain"
    fi
}

case "${1:-}" in
    open)
        [ "$#" = 4 ] || exit 2
        close
        iptables -N "$chain"
        trap close EXIT
        trap 'exit 1' HUP INT TERM
        iptables -A "$chain" -s "$2" -d "$3/32" -p tcp --dport "$4" -j ACCEPT
        iptables -I INPUT 1 -i wlan0 -p tcp -j "$chain"
        trap - EXIT HUP INT TERM
        ;;
    close) close ;;
    *) exit 2 ;;
esac
