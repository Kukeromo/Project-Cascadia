#!/bin/sh
# The battery over time, for the USB-host power numbers
# (docs/research/p105-usb-host.md).  On the iPad:
#
#   sh drain-log.sh LABEL [SECONDS] [INTERVAL]   > /root/drain-LABEL.txt
#
# One line every INTERVAL seconds (default 10) for SECONDS (default 600):
# time, charge %, voltage mV, current mA (negative: draining), backlight,
# and whether the PMU sees VBUS. A dash means the reading was unavailable.
# The mean and runtime estimate use only samples with a current reading.
LABEL=${1:-run}; DUR=${2:-600}; STEP=${3:-10}
B=/sys/class/power_supply/battery
USB=/sys/class/power_supply/apple-pmu-usb

# Decimal input only. Keep the values in range for shell arithmetic.
decimal() {
    case "$1" in ''|*[!0-9]*|0?*|??????????*) return 1 ;; esac
}
if ! decimal "$DUR" || ! decimal "$STEP" || [ "$STEP" -eq 0 ]; then
    echo "Expected whole seconds and a positive interval" >&2
    exit 64
fi

# A gauge refresh can fail. Never insert an empty field into arithmetic.
reading() {
    value=$(cat "$1" 2>/dev/null) || value=
    if decimal "${value#-}" && [ "$value" -ge "$2" ] && [ "$value" -le "$3" ]; then
        echo "$((value / ${4:-1}))"
    else
        echo -
    fi
}

vbus() {
    # Use the driver's last observation of status 0x0a bit 6. It polls
    # once a second and keeps the previous value if a poll fails.
    if [ -d "$USB" ]; then
        reading "$USB/online" 0 1
        return
    fi
    # Older kernels without the charger driver use the original direct read.
    status=$(i2cget -f -y 0 0x3c 0x0a 2>/dev/null) || status=
    case "$status" in
        0x[[:xdigit:]][[:xdigit:]]) echo "$(( (status >> 6) & 1 ))" ;;
        *) echo - ;;
    esac
}

BL=$(ls -d /sys/class/backlight/* 2>/dev/null | head -1)
BL=${BL:+$BL/brightness}
role=$(cat /sys/bus/platform/devices/*.phy/otg_role 2>/dev/null) || role=-
case "$role" in host|device) ;; *) role=- ;; esac
full=$(reading "$B/charge_full" 1 65534000)
capacity=-
[ "$full" = - ] || capacity=${full}uAh
printf '# %s  %s  role=%s  charge_full=%s  backlight=%s\n' \
    "$LABEL" "$(date)" "$role" "$capacity" "$(reading "$BL" 0 999999999)"
echo "# t_s pct mV mA bl vbus"
t=0; sum=0; n=0
while :; do
    mA=$(reading "$B/current_now" -32768000 32767000 1000)
    pct=$(reading "$B/capacity" 0 100)
    mv=$(reading "$B/voltage_now" 1 65534000 1000)
    bl=$(reading "$BL" 0 999999999)
    echo "$t $pct $mv $mA $bl $(vbus)"
    if [ "$mA" != - ]; then
        sum=$((sum + mA)); n=$((n + 1))
    fi
    t=$((t + STEP))
    [ "$t" -le "$DUR" ] || break
    sleep "$STEP" || exit 1
done
if [ "$n" -eq 0 ]; then
    echo "# mean unavailable (no current readings)"
    exit 0
fi
mean=$((sum / n))
if [ "$mean" -lt 0 ] && [ "$full" != - ]; then
    # 60 / 1000 = 3 / 50 keeps the uAh to mA-min conversion in 32 bits.
    mins=$(( full * 3 / 50 / (-mean) ))
    echo "# mean ${mean} mA over $n samples: a full battery lasts $((mins / 60)) h $((mins % 60)) min at this draw"
else
    echo "# mean ${mean} mA over $n samples"
fi
