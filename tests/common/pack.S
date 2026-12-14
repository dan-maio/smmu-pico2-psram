/* The asset pack: in flash on hardware, in the image on QEMU. */
    .section .asset, "a"
    .balign 4096
    .global asset_pack, asset_pack_end
asset_pack:
    .incbin PACK_FILE
asset_pack_end:
