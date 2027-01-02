#!/bin/sh
# Copyright (C) 2027, The AROS Development Team. All rights reserved.
# Give a GRUB rescue image a partition table that names its filesystems.
# Partition 1 (type 0xCD) holds the ISO 9660 filesystem, partition 2 (0xEF)
# the EFI boot files. The same image boots from optical media and disks, and
# macOS can open it.
set -eu
xorriso=$1
input=$2
output=$3
mbr=$4

work=$(mktemp -d "$output.tmp.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
trap 'exit 1' HUP INT TERM

# Optical media boot the EFI image from the ISO tree, disks from a partition.
"$xorriso" -osirrox on -indev "$input" -extract /efi.img "$work/efi.img"

# Sector 16 of the partition needs its own volume descriptors, so the
# filesystem starts at 16 * 2048 bytes and stays readable from sector 0.
# xorriso does not take the name trees of the input over, so ask for them.
"$xorriso" -indev "$input" -outdev "$work/live.iso" \
    -preparer_id "The AROS Dev Team (www.aros.org)" \
    -hfsplus off \
    -joliet on \
    -compliance iso_9660_1999:allow_dir_id_ext \
    -boot_image any discard \
    -boot_image any cat_path=/boot.catalog \
    -boot_image grub bin_path=/boot/grub/i386-pc/eltorito.img \
    -boot_image grub grub2_boot_info=on \
    -boot_image any boot_info_table=on \
    -boot_image any load_size=2048 \
    -boot_image grub grub2_mbr="$mbr" \
    -boot_image any next \
    -append_partition 2 0xef "$work/efi.img" \
    -boot_image any efi_path=/efi.img \
    -boot_image any platform_id=0xef \
    -boot_image any emul_type=no_emulation \
    -boot_image any partition_offset=16 \
    -boot_image any iso_mbr_part_type=0xcd \
    -boot_image any mbr_force_bootable=on

# macOS mounts ISO 9660 from a partitioned image only if the partition has a
# CD sector type. MBR and GPT cannot name one, so add an Apple partition map
# with 2048 byte blocks. xorriso leaves this part of the system area empty.
be32()
{
    printf '%b' "$(printf '\\0%03o\\0%03o\\0%03o\\0%03o' \
        $(($1 >> 24 & 255)) $(($1 >> 16 & 255)) \
        $(($1 >> 8 & 255)) $(($1 & 255)))"
}

# map block, partition name, type, first block, number of blocks
apm_entry()
{
    {
        printf 'PM\0\0'
        be32 2
        be32 "$4"
        be32 "$5"
        printf '%-32s%-32s' "$2" "$3" | tr ' ' '\0'
        be32 0
        be32 "$5"
        be32 3
    } > "$work/entry"
    dd if="$work/entry" of="$work/live.iso" bs=2048 seek="$1" conv=notrunc \
        2>/dev/null
}

# macOS rejects a map that ends before the image does, so the second entry
# covers the EFI partition as well.
blocks=$(($(wc -c < "$work/live.iso") / 2048))
apm_entry 1 Apple Apple_partition_map 1 2
apm_entry 2 AROS CD_ROM_Mode_2_Form_1 16 $((blocks - 16))

# Driver descriptor: signature and block size. The other four bytes continue
# the boot code of GRUB, which leaves room for them at its start.
printf 'ER\010\0\353\002\377\377' > "$work/entry"
dd if="$work/entry" of="$work/live.iso" bs=2048 conv=notrunc 2>/dev/null

mv -f "$work/live.iso" "$output"
