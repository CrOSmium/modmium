#!/bin/bash
# by whypasswords
#devkey.sh - a really bad script to resign ig nothing much else im still learning shell

KEYDIR="build-utils/keys/devkeys"

cleanup() {
    rm -f kern_*.bin config_*.txt check_p*.bin
    rm -rf cros_sign_backups
}
trap cleanup EXIT

# inspect without modifying cause i dont like destrutive operations
check_image() {
    local TARGET="$1"
    if [[ -z "$TARGET" || ! -f "$TARGET" ]]; then
        echo "Usage: $0 check <path/to/image.bin>"
        exit 1
    fi

    echo "Inspecting $TARGET..."
    echo "----------------------------------------"

    # some sha1 stuff
    local DEV_REC_SHA1=$(futility show "${KEYDIR}/recovery_kernel_data_key.vbpubk" 2>/dev/null | grep "Key sha1sum" | awk '{print $NF}')
    local DEV_KERN_SHA1=$(futility show "${KEYDIR}/kernel_data_key.vbpubk" 2>/dev/null | grep "Key sha1sum" | awk '{print $NF}')

    for PART in 2 4; do
        local START=$(cgpt show -i "$PART" -b "$TARGET" 2>/dev/null)
        local SIZE=$(cgpt show -i "$PART" -s "$TARGET" 2>/dev/null)

        if [[ -z "$START" || "$SIZE" -eq 0 ]]; then
            continue
        fi

        dd if="$TARGET" of="check_p${PART}.bin" bs=512 skip="$START" count="$SIZE" status=none

        local INFO=$(futility show "check_p${PART}.bin" 2>/dev/null)
        if [[ -z "$INFO" ]]; then
            continue
        fi

        local SIG_STATUS=$(echo "$INFO" | grep "Body verification" | sed 's/^[[:space:]]*//')
        local KERNVER=$(echo "$INFO" | grep "Kernel version" | awk '{print $NF}')
        local DATA_SHA1=$(echo "$INFO" | grep "Data key sha1sum" | awk '{print $NF}')
        local CMDLINE=$(futility dump_kernel_config "check_p${PART}.bin" 2>/dev/null)

        echo "Partition ${PART}:"
        echo "  Signature : ${SIG_STATUS:-Invalid/Missing}"
        echo "  Kernver   : ${KERNVER}"

        # compare the key hash against the devkeys one to check
        if [[ "$DATA_SHA1" == "$DEV_REC_SHA1" || "$DATA_SHA1" == "$DEV_KERN_SHA1" ]]; then
            echo "  Signed By : DEVKEYS (SHA1: ${DATA_SHA1})"
        else
            echo "  Signed By : MPKEYS / OTHER (official/unknown keys - SHA1: ${DATA_SHA1})"
        fi

        # Check if verity / rootfs verification is disabled
        if echo "$CMDLINE" | grep -qE "dm_verity\.dev_wait=0|cros_debug"; then
            echo "  Verity    : disabled"
        else
            echo "  Verity    : enabled"
        fi
        echo "----------------------------------------"
    done
}

# if the user runs check we check
if [[ "$1" == "check" ]]; then
    check_image "$2"
    exit 0
fi

# directly yoinked from build-image.sh :whale:
if [[ $EUID -ne 0 ]]; then
  echo "This script must be run as root, elevating with sudo..."
  echo $USER >.realuser
  sudo "$0" "$@"
  exit $?
  echo "Usage:"
  echo "  Sign  : sudo $0 <path/to/image_or_shim.bin> [optional_kernver]"
  echo "  Check : $0 check <path/to/image_or_shim.bin>"
  exit 1
fi
IMAGE="$1"
CUSTOM_KERNVER="$2"

if [[ -z "$IMAGE" || ! -f "$IMAGE" ]]; then
    echo "Error: File not found."
    echo "Usage: sudo $0 <path/to/image_or_shim.bin> [optional_kernver]"
    exit 1
fi

if [[ -n "$CUSTOM_KERNVER" ]]; then
    if ! [[ "$CUSTOM_KERNVER" =~ ^[0-9A-Fa-f]{1,2}$ ]]; then
        echo "Error: Kernver must be a 1 or 2 digit hex value without '0x' (e.g., 5, 6, 10)."
        exit 1
    fi
fi

OUT_IMAGE="devkeys-$(basename "$IMAGE")"
echo "Copying $IMAGE to $OUT_IMAGE..."
cp "$IMAGE" "$OUT_IMAGE"

resign_partition() {
    local PART=$1
    local KEYBLOCK=$2
    local PRIVKEY=$3
    local EDIT_CMD=$4

    local START=$(cgpt show -i "$PART" -b "$OUT_IMAGE" 2>/dev/null)
    local SIZE=$(cgpt show -i "$PART" -s "$OUT_IMAGE" 2>/dev/null)

    if [[ -z "$START" || "$SIZE" -eq 0 ]]; then
        return 1
    fi

    dd if="$OUT_IMAGE" of="kern_${PART}.bin" bs=512 skip="$START" count="$SIZE" status=none

    if ! futility dump_kernel_config "kern_${PART}.bin" > "config_${PART}.txt" 2>/dev/null; then
        rm -f "kern_${PART}.bin" "config_${PART}.txt"
        return 1
    fi

    local KERNVER
    if [[ -n "$CUSTOM_KERNVER" ]]; then
        KERNVER="$CUSTOM_KERNVER"
    else
        KERNVER=$(futility show "kern_${PART}.bin" | grep "Kernel version" | sed 's/^.*: //')
    fi

    echo "Resigning kernel partition ${PART} with kernver ${KERNVER}..."

    if [[ "$EDIT_CMD" == "rootuuid" ]]; then
        local ROOT_UUID=$(cgpt show -i 3 -u "$OUT_IMAGE")
        sed -i "s|root=PARTUUID=[^ ]*|root=PARTUUID=$ROOT_UUID|g" "config_${PART}.txt"
        sed -i "s|dm_verity.dev_wait=1|dm_verity.dev_wait=0|g" "config_${PART}.txt"
    elif [[ "$EDIT_CMD" == "debug" ]]; then
        sed -i "s|cros_secure|cros_debug|g" "config_${PART}.txt"
    fi

    futility vbutil_kernel --repack "kern_${PART}_signed.bin" \
        --keyblock "$KEYBLOCK" \
        --signprivate "$PRIVKEY" \
        --config "config_${PART}.txt" \
        --version "$KERNVER" \
        --oldblob "kern_${PART}.bin"

    dd if="kern_${PART}_signed.bin" of="$OUT_IMAGE" bs=512 seek="$START" count="$SIZE" conv=notrunc status=none
    return 0
}

if ! resign_partition 2 "${KEYDIR}/recovery_kernel.keyblock" "${KEYDIR}/recovery_kernel_data_key.vbprivk" "rootuuid"; then
    echo "error: couldn't find/sign partition on partition 2. check ur usage."
    exit 1
fi

#some dont have a partition 4
if ! resign_partition 4 "${KEYDIR}/kernel.keyblock" "${KEYDIR}/kernel_data_key.vbprivk" "debug"; then
    echo "No kernel found on partition 4, skipping..."
fi

for part in 9 10; do
    if resign_partition "$part" "${KEYDIR}/minios_kernel.keyblock" "${KEYDIR}/minios_kernel_data_key.vbprivk" "debug"; then
        echo "Signed miniOS partition ${part}." # *noob mode*
    fi
done

sync
echo "Done, saved file saved as: $OUT_IMAGE"
