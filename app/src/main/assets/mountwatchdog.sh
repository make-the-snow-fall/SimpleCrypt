#!/system/bin/sh
# Watches an app process and tears down its root mounts when it goes away.
#
# The kernel keeps a dm-crypt mount alive independently of the app that set it
# up, so a kill leaves the decrypted data reachable. This runs detached as root
# and outlives the app, which is the only way to undo that.
#
# Usage: mountwatchdog <app_pid>
APP_PID="$1"

if [ -z "$APP_PID" ]; then
    exit 2
fi

# Wait for the app to disappear. /proc/<pid> is the cheapest reliable check.
while [ -d "/proc/$APP_PID" ]; do
    sleep 1
done

# The mount lives in init's namespace, so the umount has to run there.
for MOUNT_POINT in $(grep simplecrypt /proc/mounts | awk '{print $2}' | sort -u); do
    nsenter -t 1 -m -- umount "$MOUNT_POINT" 2>/dev/null
done

for DM_NAME in $(dmctl list devices 2>/dev/null | grep '^simplecrypt' | cut -d: -f1); do
    dmctl delete "$DM_NAME" 2>/dev/null
done

# Hand every usb-storage interface back so the app's own USB path works again.
for INTERFACE in $(ls /sys/bus/usb/devices/ 2>/dev/null | grep ':'); do
    DRIVER=$(readlink "/sys/bus/usb/devices/$INTERFACE/driver" 2>/dev/null)
    case "$DRIVER" in
        *usb-storage*)
            echo "$INTERFACE" > /sys/bus/usb/drivers/usb-storage/unbind 2>/dev/null
            echo "$INTERFACE" > /sys/bus/usb/drivers/usbfs/bind 2>/dev/null
            ;;
    esac
done

for LOOP in $(losetup -a 2>/dev/null | grep '/files/containers/' | cut -d: -f1); do
    losetup -d "$LOOP" 2>/dev/null
done

for DIR in /storage/emulated/0/SimpleCrypt/mounts/*; do
    rmdir "$DIR" 2>/dev/null
done

exit 0
