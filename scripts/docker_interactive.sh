#!/usr/bin/env bash
set -e

KVER=$(ls /lib/modules/ | grep amd64 | head -1)
if [ -z "$KVER" ]; then
    echo "[!] No kernel found in /lib/modules/"
    exit 1
fi

KDIR=$(ls -d /usr/src/linux-headers-"${KVER}" 2>/dev/null | head -1)
if [ -z "$KDIR" ]; then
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

echo "[*] Building kernel module"
make KDIR="${KDIR}"

echo "[*] Building userspace tool (static)"
make -C user/ CFLAGS="-Wall -O2 -static"

echo "[*] Creating disk image"
dd if=/dev/zero of=/tmp/disk.img bs=512 count=4096 2>/dev/null

echo "[*] Building initramfs"
INITDIR=$(mktemp -d)
mkdir -p "${INITDIR}"/{bin,sbin,dev,proc,sys,mnt/simplefs,tmp}

cp /bin/busybox "${INITDIR}/bin/"
for cmd in sh mount umount insmod rmmod mknod losetup poweroff \
           ls cat echo mkdir dd; do
    ln -sf busybox "${INITDIR}/bin/${cmd}"
done

cp simplefs.ko           "${INITDIR}/"
cp user/simplefs_tool    "${INITDIR}/bin/"
cp /tmp/disk.img         "${INITDIR}/disk.img"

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

cat > "${INITDIR}/init" << 'INIT_EOF'
#!/bin/sh
mount -t proc    none /proc
mount -t sysfs   none /sys
mount -t devtmpfs none /dev 2>/dev/null || mdev -s 2>/dev/null || true

[ -f /loop.ko ] && insmod /loop.ko

mknod /dev/loop0 b 7 0 2>/dev/null || true

echo "=== SimpleFS interactive shell ==="
echo ""

losetup /dev/loop0 /disk.img
insmod /simplefs.ko sb1_sector=0 sb2_sector=1 sectors_per_file=4 max_name_len=8
mount -t simplefs /dev/loop0 /mnt/simplefs

echo "Filesystem mounted at /mnt/simplefs"
echo ""
echo "Available commands:"
echo "  simplefs_tool /mnt/simplefs demo"
echo "  simplefs_tool /mnt/simplefs hashes"
echo "  simplefs_tool /mnt/simplefs sectors <N>"
echo "  simplefs_tool /mnt/simplefs zero"
echo "  simplefs_tool /mnt/simplefs erase"
echo "  ls /mnt/simplefs"
echo ""
echo "Type 'poweroff' to exit."
echo ""

exec /bin/sh
INIT_EOF
chmod +x "${INITDIR}/init"

(cd "${INITDIR}" && find . | cpio -o -H newc 2>/dev/null | gzip > /tmp/initramfs.cpio.gz)

echo "[*] Booting QEMU (kernel ${KVER}) — interactive mode"

QEMU_ARGS=(
    -kernel  "${VMLINUZ}"
    -initrd  /tmp/initramfs.cpio.gz
    -append  "console=ttyS0 quiet panic=-1 init=/init"
    -nographic
    -m 512M
)

if [ -e /dev/kvm ]; then
    qemu-system-x86_64 "${QEMU_ARGS[@]}" -enable-kvm
else
    qemu-system-x86_64 "${QEMU_ARGS[@]}"
fi