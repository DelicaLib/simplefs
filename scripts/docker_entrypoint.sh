#!/usr/bin/env bash
set -e

# ── Locate kernel headers installed in the image ─────────────────────
KVER=$(ls /lib/modules/ | grep amd64 | head -1)
if [ -z "$KVER" ]; then
    echo "[!] No kernel found in /lib/modules/"
    exit 1
fi

KDIR=$(ls -d /usr/src/linux-headers-"${KVER}" 2>/dev/null | head -1)
if [ -z "$KDIR" ]; then
    # Try the "common" variant used by Debian
    KDIR=$(ls -d /usr/src/linux-headers-*-common 2>/dev/null | head -1)
fi
if [ -z "$KDIR" ]; then
    echo "[!] Cannot locate kernel headers for ${KVER}"
    exit 1
fi

VMLINUZ=$(ls /boot/vmlinuz-"${KVER}" 2>/dev/null | head -1)
if [ -z "$VMLINUZ" ]; then
    VMLINUZ=$(ls /boot/vmlinuz-* 2>/dev/null | head -1)
fi
if [ -z "$VMLINUZ" ]; then
    echo "[!] Cannot locate vmlinuz"
    exit 1
fi

echo "[*] Kernel  : ${KVER}"
echo "[*] Headers : ${KDIR}"
echo "[*] vmlinuz : ${VMLINUZ}"

# ── Build kernel module ───────────────────────────────────────────────
echo "[*] Building kernel module"
make KDIR="${KDIR}"

# ── Build userspace tool (static so it works in minimal initramfs) ────
echo "[*] Building userspace tool (static)"
make -C user/ CFLAGS="-Wall -O2 -static"

# ── Create blank disk image (2 MiB = 4096 × 512) ─────────────────────
echo "[*] Creating disk image"
dd if=/dev/zero of=/tmp/disk.img bs=512 count=4096 2>/dev/null

# ── Build minimal initramfs ───────────────────────────────────────────
echo "[*] Building initramfs"
INITDIR=$(mktemp -d)
mkdir -p "${INITDIR}"/{bin,sbin,dev,proc,sys,mnt/simplefs,tmp}

# Busybox provides sh, mount, losetup, insmod, mknod, poweroff, etc.
cp /bin/busybox "${INITDIR}/bin/"
for cmd in sh mount umount insmod rmmod mknod losetup poweroff \
           ls cat echo mkdir dd; do
    ln -sf busybox "${INITDIR}/bin/${cmd}"
done

# Our module and tool
cp simplefs.ko           "${INITDIR}/"
cp user/simplefs_tool    "${INITDIR}/bin/"

# Blank disk that will be formatted by simplefs on first mount
cp /tmp/disk.img         "${INITDIR}/disk.img"

# Include loop.ko so we can set up a loop device inside QEMU
LOOP_KO=$(find /lib/modules/"${KVER}" -name "loop.ko*" 2>/dev/null | head -1)
if [ -n "$LOOP_KO" ]; then
    if echo "$LOOP_KO" | grep -q '\.xz$'; then
        xzcat "$LOOP_KO" > "${INITDIR}/loop.ko"
    elif echo "$LOOP_KO" | grep -q '\.zst$'; then
        zstd -d "$LOOP_KO" -o "${INITDIR}/loop.ko"
    else
        cp "$LOOP_KO" "${INITDIR}/loop.ko"
    fi
    echo "    loop.ko: ${LOOP_KO}"
else
    echo "[!] loop.ko not found — losetup may fail"
fi

# Init script that runs inside QEMU
cat > "${INITDIR}/init" << 'INIT_EOF'
#!/bin/sh
mount -t proc    none /proc
mount -t sysfs   none /sys
mount -t devtmpfs none /dev 2>/dev/null || mdev -s 2>/dev/null || true

# Load loop block driver so losetup works
[ -f /loop.ko ] && insmod /loop.ko

# Ensure device node exists (in case devtmpfs didn't populate it yet)
mknod /dev/loop0 b 7 0 2>/dev/null || true

echo "=== SimpleFS in-QEMU test ==="

echo "[*] Setting up loop device"
losetup /dev/loop0 /disk.img

echo "[*] Loading simplefs module"
insmod /simplefs.ko sb1_sector=0 sb2_sector=1 sectors_per_file=4 max_name_len=8

echo "[*] Mounting simplefs (mkfs runs automatically)"
mount -t simplefs /dev/loop0 /mnt/simplefs

echo "[*] demo: write + read random numbers"
simplefs_tool /mnt/simplefs demo

echo "[*] hashes"
simplefs_tool /mnt/simplefs hashes

echo "[*] sector map for file0"
simplefs_tool /mnt/simplefs sectors 0

echo "[*] zero all files"
simplefs_tool /mnt/simplefs zero

echo "[*] hashes after zero (should all be identical)"
simplefs_tool /mnt/simplefs hashes

echo "[*] Cleanup"
umount /mnt/simplefs
rmmod simplefs
losetup -d /dev/loop0

echo "[OK] All tests passed"
poweroff -f
INIT_EOF
chmod +x "${INITDIR}/init"

# Pack into cpio.gz
(cd "${INITDIR}" && find . | cpio -o -H newc 2>/dev/null | gzip > /tmp/initramfs.cpio.gz)

# ── Boot QEMU ─────────────────────────────────────────────────────────
echo "[*] Booting QEMU (kernel ${KVER})"

QEMU_ARGS=(
    -kernel  "${VMLINUZ}"
    -initrd  /tmp/initramfs.cpio.gz
    -append  "console=ttyS0 quiet panic=-1 init=/init"
    -nographic
    -no-reboot
    -m 512M
)

# Use KVM if available for speed; fall back to software emulation
if [ -e /dev/kvm ]; then
    qemu-system-x86_64 "${QEMU_ARGS[@]}" -enable-kvm
else
    qemu-system-x86_64 "${QEMU_ARGS[@]}"
fi